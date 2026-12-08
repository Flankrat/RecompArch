// SPDX-License-Identifier: GPL-2.0-only
// Expansion Interface: the IPL device (RTC / SRAM / UART) on channel 0, and for a GameCube
// game what is plugged into its two slots (config.h gcSlotA / gcSlotB, Dolphin's SlotA /
// SlotB): a memory card, whose saves are kept as .gci files (gci_folder.h), or a GameCube
// Microphone, or nothing. Slot A is channel 0 device 0, slot B channel 1 device 0. The memory
// card follows Dolphin's CEXIMemoryCard, the microphone its CEXIMic (GPL-2.0-or-later).
#include "hw.h"
#include "gci_folder.h"
#include "../save_backup.h"
#include "../audio/mic_in.h"
#include "../config.h"
#include "../dolphin_flags.h"
#include "../input/mapping.h"
#include "../input/gc_mapping.h"
#include "../ios/disc.h"
#include "../ios/ios.h"
#include "../cpu/cpu.h"
#include "../kernel/memory.h"
#include "../kernel/scheduler.h"
#include "../log.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <vector>

// The real-time clock: seconds since 2000-01-01 in local time (the GameCube/Wii epoch)
uint32_t EXI_RtcSeconds()
{
    time_t now = time(nullptr);
    struct tm lt;
    localtime_s(&lt, &now);
    return (uint32_t)(_mkgmtime(&lt) - 946684800);
}

namespace
{
// a device on an EXI channel: bytes go back and forth while it is selected
struct EXIDevice
{
    virtual ~EXIDevice() = default;
    virtual void TransferByte(uint8_t& data) = 0;
    virtual void SetCS(bool selected) = 0;
    virtual bool InterruptSet() { return false; }
    // DMA: a memory card moves whole blocks; other devices take it byte by byte
    virtual bool BlockDMA() const { return false; }
    virtual void DMARead(uint32_t, uint32_t) {}
    virtual void DMAWrite(uint32_t, uint32_t) {}
};

void OpenCards();   // below: the memory cards, whose flash IDs are part of SRAM

// The boot ROM's Western font where the SDK reads it (0x1FCF00, at most 0x3000 bytes), made
// from a free font (tools/rom_font.py): Yay0-compressed, as on a console
constexpr uint32_t kRomFontAnsi = 0x1FCF00;
const uint8_t kRomFontAnsiData[] = {
#include "rom_font_ansi.inc"
};

uint8_t RomByte(uint32_t addr)
{
    if (addr >= kRomFontAnsi && addr - kRomFontAnsi < sizeof(kRomFontAnsiData)) return kRomFontAnsiData[addr - kRomFontAnsi];
    return 0;
}

struct IPLDevice : EXIDevice
{
    uint32_t cmd = 0;
    int cmdBytes = 0;
    uint32_t cursor = 0;
    uint8_t sram[0x44] = {};
    uint8_t rtcFlags = 0;
    std::string uart;

    void SetCS(bool) override
    {
        cmd = 0;
        cmdBytes = 0;
        cursor = 0;
    }

    void UpdateRTC()
    {
        uint32_t rtc = EXI_RtcSeconds();
        sram[0] = rtc >> 24; sram[1] = rtc >> 16; sram[2] = rtc >> 8; sram[3] = rtc;
    }

    void TransferByte(uint8_t& data) override
    {
        if (cmdBytes < 4)
        {
            cmd = (cmd << 8) | data;
            data = 0xFF;
            if (++cmdBytes == 4)
                UpdateRTC();
            return;
        }
        bool write = (cmd >> 31) & 1;
        uint32_t addr = (cmd >> 6) & 0x1FFFFFF;
        if (addr < 0x200000)
        {
            // the boot ROM: there is none, but GameCube games read its Western font
            // (OSInitFont; rom_font_ansi.inc, tools/rom_font.py); everything else reads 0
            // (the Japanese font too, for now; on Wii fonts come from the NAND)
            if (!write) data = RomByte(addr + cursor++);
        }
        else if (addr >= 0x800000 && addr < 0x800000 + 0x44)
        {
            OpenCards();
            uint32_t a = (addr - 0x800000 + cursor++) % 0x44;
            if (write) sram[a] = data;
            else data = sram[a];
        }
        else if (addr >= 0x800400 && addr < 0x800450)
        {
            if (addr == 0x800400)
            {
                if (write)
                {
                    if (data == '\r' || data == '\n')
                    {
                        if (!uart.empty()) LOG_INFO("[UART] {}", uart);
                        uart.clear();
                    }
                    else if (data) uart += (char)data;
                }
                else data = 0;
            }
        }
        else if (addr >= 0x840000 && addr < 0x840040 && addr - 0x840000 == 0x20)
        {
            if (write) rtcFlags = data;
            else data = rtcFlags;
        }
        else if (addr >= 0xC00000 && addr < 0xC00008)
        {
            if (addr == 0xC00004 && write)
            {
                if (data == '\r' || data == '\n') { if (!uart.empty()) LOG_INFO("[UART] {}", uart); uart.clear(); }
                else if (data) uart += (char)data;
            }
        }
    }
};

IPLDevice s_ipl;

// A Nintendo memory card (16 Mbit, 251 blocks, unless the game needs another size). The card is built in memory from the game's
// .gci files at start (formatted, so the game never asks to format it), and its saves are
// written back to .gci files after the game writes to it.
struct MemoryCard : EXIDevice
{
    // 16 Mbit (2 MiB), unless Dolphin's settings give the game another size (MemoryCardSize:
    // Pokemon Box Ruby & Sapphire (Japan) wants the 4 Mbit Memory Card 59 it came with); set in
    // Open, a power of two (the address masks below)
    uint32_t sizeMbit = 16;
    uint32_t size = 16 * 1024 * 8 * 16;
    enum : uint8_t { ST_BUSY = 0x80, ST_UNLOCKED = 0x40, ST_ERASE_ERR = 0x10, ST_PROGRAM_ERR = 0x08, ST_READY = 0x01 };
    enum : uint8_t
    {
        CMD_ID = 0x00, CMD_SET_INTERRUPT = 0x81, CMD_READ_STATUS = 0x83, CMD_READ_ID = 0x85, CMD_CLEAR_STATUS = 0x89,
        CMD_SECTOR_ERASE = 0xF1, CMD_PAGE_PROGRAM = 0xF2, CMD_CHIP_ERASE = 0xF4, CMD_READ_ARRAY = 0x52,
    };

    std::vector<uint8_t> data;
    gci::Folder folder;   // where the saves live, one .gci file each
    uint8_t command = 0, status = ST_BUSY | ST_UNLOCKED | ST_READY;   // unlocked: no DSP handshake needed
    uint32_t position = 0, address = 0;
    std::array<uint8_t, 128> program{};
    uint8_t interruptSwitch = 0;
    bool interrupt = false;

    static void LogNotes(const std::vector<std::string>& notes)
    {
        for (const std::string& n : notes) LOG_INFO("memory card: {}", n);
    }

    // Builds the card from the game's .gci files in memcard/<region>/<cardFolder>/ ("Card A",
    // or "Card B" for a second card in slot B). A card file from before saves were kept this way
    // (memcard/<ID>_A.raw) has its saves moved into the folder once, and is then renamed to
    // <ID>_A.raw.converted (kept, not deleted). flashId: the slot's flash ID in SRAM.
    const char* slotName = "A";
    void Open(const std::string& gameId, const std::filesystem::path& memcardDir, const char* cardFolder = "Card A",
              const uint8_t* flashId = nullptr)
    {
        namespace fs = std::filesystem;
        // the card's size (Dolphin's EXI.cpp: the 4 Mbit card shifted left by MemoryCardSize, 0-4)
        uint32_t sizeOverride;
        if (DolphinValue_For(gameId, DV_MEMCARD_SIZE, sizeOverride) && sizeOverride <= 4)
        {
            sizeMbit = 4u << sizeOverride;
            LOG_INFO("memory card: {} Mbit ({} blocks), as Dolphin's settings give this game", sizeMbit, sizeMbit * 16 - 5);
        }
        size = sizeMbit * 1024 * 8 * 16;
        folder.dir = memcardDir / gci::RegionFolder(gameId) / cardFolder;
        // before the session's first change to its saves: the folder as it was (save_backup.h)
        folder.beforeChange = [dir = folder.dir] { SaveBackup_Before(dir); };
        folder.gameCode = gameId.substr(0, 4);
        std::vector<std::string> notes;
        std::vector<gci::File> files = folder.Load(notes);
        size_t fromFolder = files.size();

        fs::path raw = memcardDir / (gameId + "_A.raw");
        std::vector<uint8_t> old;
        bool convert = false;
        std::error_code ec;
        if (fs::exists(raw, ec))
        {
            old.assign(size, 0xFF);
            FILE* f = nullptr;
            if (!_wfopen_s(&f, raw.c_str(), L"rb") && f)
            {
                fread(old.data(), 1, size, f);
                fclose(f);
            }
            std::vector<gci::File> rawFiles;
            if (gci::ReadCard(old.data(), size, rawFiles, notes))
            {
                convert = true;
                std::set<std::string> have;
                for (const gci::File& g : files) have.insert(g.Key());
                for (gci::File& g : rawFiles)   // a save in both places: the .gci file wins
                    if (have.insert(g.Key()).second) files.push_back(std::move(g));
            }
            else
                notes.push_back(raw.filename().string() + " is not a formatted card; left as it is");
        }

        data.assign(size, 0xFF);   // erased flash
        Format(flashId ? flashId : &s_ipl.sram[4 + 0x14]);
        gci::WriteCard(data.data(), size, files, notes);
        if (convert)
        {
            folder.Sync(data.data(), size, notes);   // writes the card file's saves as .gci files
            fs::path done = raw;
            done += ".converted";
            fs::rename(raw, done, ec);
            notes.push_back("moved the saves of " + raw.filename().string() + " into the folder; the old file is now " +
                            done.filename().string());
        }
        LogNotes(notes);
        LOG_INFO("memory card: slot {} holds {} saves ({} from .gci files) in {}", slotName, files.size(), fromFolder,
                 folder.dir.string());
    }

    static void Checksum(uint8_t* area, size_t size, uint8_t* out) { gci::Checksum(area, size, out); }

    // An empty, formatted card, as the memory card library's CARDFormat makes one (Dolphin's
    // GCMemcard::Format): the header with the serial from the slot's flash ID, then two copies
    // each of the empty directory and block allocation table. Saves the game the "the Memory
    // Card is corrupted and must be formatted" question on first use.
    void Format(const uint8_t* flashId)
    {
        gci::FormatCard(data.data(), size, (uint16_t)sizeMbit, flashId);   // (gci_folder.h; also the Save Manager's exports)
    }

    // The game wrote to [off, off+len) of the card. The .gci files are written once the
    // game has stopped writing for half a second (FlushSoon): creating a save writes
    // thousands of 128-byte pages, and the directory is only updated at the end, so reading
    // the card back in the middle would see a save that is half there.
    uint64_t lastWrite = 0;   // timebase of the last write not written out yet (0: none)

    void Save(uint32_t, uint32_t) { lastWrite = Timebase_Now() | 1; }

    // RECOMP_CARD_LOG=1 (or =N for the first N lines; 1 means 400): logs the card's erases,
    // page writes and reads (their addresses), for a save that never seems to finish. One
    // count shared by all three, so the log shows them in the order the game issued them.
    static bool CardLogNext()
    {
        static int left = [] {
            const char* e = getenv("RECOMP_CARD_LOG");
            if (!e) return 0;
            int n = atoi(e);
            return n > 1 ? n : 400;
        }();
        return left > 0 && left--;
    }

    // writes the saves out half a second after the game's last write to the card (runs on
    // every scheduler pass, kernel/scheduler.h)
    void FlushSoon()
    {
        if (lastWrite && Timebase_Now() - lastWrite > TB_FREQ / 2)
        {
            lastWrite = 0;
            std::vector<std::string> notes;
            folder.Sync(data.data(), size, notes);
            LogNotes(notes);
        }
    }

    void SetCS(bool selected) override
    {
        if (selected) { position = 0; return; }
        // deselected: an erase or program command takes effect
        switch (command)
        {
        case CMD_SECTOR_ERASE:
            if (position > 2)
            {
                uint32_t block = address & (size - 1) & ~0x1FFFu;
                if (CardLogNext()) LOG_INFO("memory card {}: erase block {:x}", slotName, block);
                memset(data.data() + block, 0xFF, 0x2000);
                Save(block, 0x2000);
                // busy until the erase is done, a little later (Dolphin: the same)
                status = (status | ST_BUSY) & ~ST_READY;
                CmdDoneLater();
            }
            break;
        case CMD_CHIP_ERASE:
            if (position > 2)
            {
                std::fill(data.begin(), data.end(), 0xFF);
                Save(0, size);
            }
            break;
        case CMD_PAGE_PROGRAM:
            if (position >= 5)
            {
                uint32_t page = address & (size - 1) & ~0x1FFu;
                if (CardLogNext()) LOG_INFO("memory card {}: write {:x}, {} bytes", slotName, address & (size - 1), position - 5);
                for (uint32_t n = 0, i = 0; n < position - 5; n++)
                {
                    data[address & (size - 1)] = program[i++ & 127];
                    address = (address & ~0x1FFu) | ((address + 1) & 0x1FF);
                }
                Save(page, 0x200);
                status &= ~ST_BUSY;   // (Dolphin's PageProgram: not busy, done a little later)
                CmdDoneLater();
            }
            break;
        default: break;
        }
    }

    // the card finished an erase / program: ready again, and an interrupt if enabled
    void CmdDone()
    {
        status = (status | ST_READY) & ~ST_BUSY;
        interrupt = true;
    }

    // An erase or page write finishes (status ready, the interrupt) 5000 CPU cycles after the
    // game deselected the card, not at once (Dolphin's CmdDoneLater(5000)). The memory card
    // library starts the next step from that interrupt, so finishing at once ran a whole
    // CARDWrite (erase, 64 page writes, the directory update) inside CARDWriteAsync before it
    // even returned: One Piece: Pirates' Carnival's write callback then ran before the game had
    // stored the size it wrote, so its next write went to the same place forever ("Creating
    // game data" never ended). doneEvent: this slot's scheduler event (OpenCardsNow).
    int doneEvent = -1;
    void CmdDoneLater()
    {
        if (doneEvent < 0) { CmdDone(); return; }
        const uint64_t cpuPerTb = 12;   // the CPU runs at 12 times the timebase (GameCube and Wii)
        Sched_Cancel(doneEvent);
        Sched_ScheduleIn(doneEvent, (5000 + cpuPerTb - 1) / cpuPerTb);
    }

    bool InterruptSet() override { return interruptSwitch && interrupt; }

    void TransferByte(uint8_t& b) override
    {
        if (position == 0)
        {
            command = b;
            b = 0xFF;
            if (command == CMD_CLEAR_STATUS)
            {
                status = (status & ~(ST_PROGRAM_ERR | ST_ERASE_ERR)) | ST_READY;
                interrupt = false;
                position = 0;   // the next byte is a command again
                return;
            }
        }
        else
        {
            switch (command)
            {
            case CMD_ID:   // EXI ID: 0x80 (dummy), then the size in Mbit, big-endian
                b = position == 1 ? 0x80 : (uint8_t)(sizeMbit >> (24 - ((position - 2) & 3) * 8));
                break;
            case CMD_READ_ARRAY:
                switch (position)
                {
                case 1: address = b << 17; b = 0xFF; break;
                case 2: address |= b << 9; break;
                case 3: address |= (b & 3) << 7; break;
                case 4:
                    address |= b & 0x7F;
                    if (CardLogNext()) LOG_INFO("memory card {}: read {:x}", slotName, address & (size - 1));
                    break;
                }
                if (position > 1)
                {
                    b = data[address & (size - 1)];
                    // past the address bytes the offset inside the 512-byte page advances
                    if (position >= 9) address = (address & ~0x1FFu) | ((address + 1) & 0x1FF);
                }
                break;
            case CMD_READ_STATUS: b = status; break;
            case CMD_READ_ID: b = (uint8_t)((position == 1 || !(position & 1)) ? 0xC2 : 0x21); break;   // Nintendo card 0xC221
            case CMD_SECTOR_ERASE:
                if (position == 1) address = b << 17;
                else if (position == 2) address |= b << 9;
                b = 0xFF;
                break;
            case CMD_SET_INTERRUPT:
                if (position == 1) interruptSwitch = b;
                b = 0xFF;
                break;
            case CMD_PAGE_PROGRAM:
                switch (position)
                {
                case 1: address = b << 17; break;
                case 2: address |= b << 9; break;
                case 3: address |= (b & 3) << 7; break;
                case 4: address |= b & 0x7F; break;
                default: program[(position - 5) & 0x7F] = b; break;
                }
                b = 0xFF;
                break;
            default: b = 0xFF; break;
            }
        }
        position++;
    }

    bool BlockDMA() const override { return true; }
    void DMARead(uint32_t phys, uint32_t len) override
    {
        uint8_t* p = PhysPtr(phys);
        for (uint32_t i = 0; i < len; i++) p[i] = data[(address + i) & (size - 1)];
    }
    void DMAWrite(uint32_t phys, uint32_t len) override
    {
        const uint8_t* p = PhysPtr(phys);
        for (uint32_t i = 0; i < len; i++) data[(address + i) & (size - 1)] = p[i];
        Save(address & (size - 1), len);
    }
};

MemoryCard s_cardA, s_cardB;
bool s_cardOpened = false;

void UpdateInterrupts();
int s_evtMic = -1;   // the microphone's next interrupt (scheduler event)

// The GameCube Microphone (Dolphin's CEXIMic and its AudioCommon::Microphone, without cubeb):
// the game turns sampling on with its status (rate 11025, 22050 or 44100 Hz; a ring of 32, 64
// or 128 bytes), and is then interrupted each time a ring's worth of samples has been recorded
// (the time those samples take, from when sampling started); it reads the ring with GetBuffer.
// The samples are recorded from the computer's microphone (audio/mic_in.h) into a stream
// buffer 500 rings long, big-endian as the console's; one that fills up before the game reads
// it sets the overflow bit. The microphone's button is the GameCube controller's "Microphone"
// button of the port with the slot's number (Dolphin's Pad::GetMicButton).
struct Microphone : EXIDevice
{
    static constexpr uint32_t kDefaultRate = 11025, kRingBase = 32;
    enum : uint8_t { CMD_ID = 0x00, CMD_GET_STATUS = 0x40, CMD_SET_STATUS = 0x80, CMD_GET_BUFFER = 0x20, CMD_RESET = 0xFF };
    int slot = 0;
    uint16_t status = 0;   // Dolphin's Status: bit 14 sample rate (2 bits at 11), buff size at 13 ...
    uint32_t position = 0;
    uint8_t command = 0;
    uint32_t rate = kDefaultRate, ringBytes = kRingBase, ringSamples = kRingBase / 2;
    uint8_t ring[128] = {};
    uint32_t ringPos = 0;
    uint64_t nextInt = 0;   // the timebase of the next interrupt (0: none)
    // the stream from the host microphone (its thread writes, the game's reads)
    std::mutex lock;
    MicIn* in = nullptr;
    std::vector<int16_t> stream;
    uint32_t rpos = 0, wpos = 0, avail = 0;
    bool overflow = false;

    // Dolphin's Status bitfield (little-endian u16): out 0-3, id 4, button_unk 5-7, button 8,
    // buff_ovrflw 9, gain 10, sample_rate 11-12, buff_size 13-14, is_active 15
    bool Active() const { return (status >> 15) & 1; }
    uint32_t StatusRate() const { return kDefaultRate << ((status >> 11) & 3); }
    uint32_t StatusRingBytes() const { return kRingBase << ((status >> 13) & 3); }

    static void Recorded(void* user, const int16_t* s, size_t n)
    {
        Microphone* m = (Microphone*)user;
        std::lock_guard g(m->lock);
        if (!m->Active() || m->stream.empty()) return;
        const uint32_t size = (uint32_t)m->stream.size();
        for (size_t i = 0; i < n; i++)
        {
            uint16_t v = (uint16_t)s[i];
            m->stream[m->wpos] = (int16_t)(uint16_t)((v >> 8) | (v << 8));   // (big-endian, as the console's)
            m->wpos = (m->wpos + 1) % size;
        }
        m->avail += (uint32_t)n;
        if (m->avail > size)
        {
            // (Dolphin's MicrophoneGameCube::OnOverflow: what's there is dropped, the game told)
            m->avail = 0;
            m->overflow = true;
        }
    }

    // Dolphin's Microphone::ReadIntoBuffer: whole rings while there are enough samples
    void ReadIntoRing()
    {
        std::lock_guard g(lock);
        if (stream.empty() || avail < ringSamples) return;
        const uint32_t size = (uint32_t)stream.size();
        for (uint32_t i = 0; i < ringSamples; i++)
            memcpy(ring + i * 2, &stream[(rpos + i) % size], 2);
        avail -= ringSamples;
        rpos = (rpos + ringSamples) % size;
    }

    void ScheduleInterrupt()
    {
        const uint64_t ticks = (uint64_t)(TB_FREQ / rate) * ringSamples;
        nextInt = Timebase_Now() + ticks;
        Sched_ScheduleIn(s_evtMic, ticks);
    }

    void SetCS(bool selected) override
    {
        if (selected) position = 0;
    }

    bool InterruptSet() override
    {
        if (!nextInt || Timebase_Now() < nextInt) return false;
        if (Active()) ScheduleInterrupt();
        else nextInt = 0;
        return true;
    }

    void Start()
    {
        rate = StatusRate();
        ringBytes = StatusRingBytes();
        ringSamples = ringBytes / 2;
        {
            std::lock_guard g(lock);
            stream.assign((size_t)ringSamples * 500, 0);
            rpos = wpos = avail = 0;
        }
        ScheduleInterrupt();
        LOG_INFO("microphone (slot {}): sampling on ({} Hz, {} samples a ring)", "AB"[slot], rate, ringSamples);
        in = MicIn_Open(rate, Recorded, this);
    }
    void Stop()
    {
        MicIn_Close(in);
        in = nullptr;
    }

    void TransferByte(uint8_t& b) override
    {
        if (position == 0)
        {
            command = b;   // the first byte is the command
            b = 0xFF;
            position++;
            return;
        }
        const uint32_t pos = position - 1;
        switch (command)
        {
        case CMD_ID:
        {
            static const uint8_t kId[5] = { 0, 0x0A, 0, 0, 0 };
            if (pos < 5) b = kId[pos];
            break;
        }
        case CMD_GET_STATUS:
            if (pos >= 2) break;
            if (pos == 0)
            {
                // the button, and an overflow since the last status read
                bool button = false;
                if (Mapping_InputActive())
                {
                    const Mapping m = Mapping_InUse(GcPad_Kind(), slot);
                    button = m.custom && Mapping_Value(GcPad_Kind(), m, "mic") > 0.5f;
                }
                status = (uint16_t)((status & ~0x100u) | (button ? 0x100u : 0u));
                std::lock_guard g(lock);
                if (overflow) status |= 0x200;
                overflow = false;
            }
            b = (uint8_t)(status >> ((pos ^ 1) * 8));   // (Dolphin: the u16's bytes, high first)
            if (pos == 1) status &= ~0x200;
            break;
        case CMD_SET_STATUS:
        {
            if (pos >= 2) break;
            const bool was = Active();
            const int shift = (pos ^ 1) * 8;
            status = (uint16_t)((status & ~(0xFFu << shift)) | ((uint32_t)b << shift));
            if (!was && Active()) Start();
            else if (was && !Active()) Stop();
            break;
        }
        case CMD_GET_BUFFER:
            if (ringPos == 0) ReadIntoRing();
            b = ring[ringPos];
            ringPos = (ringPos + 1) % ringBytes;
            break;
        default:
            LOG_WARN("microphone: unknown command {:02x}", command);
            break;
        }
        position++;
    }
};

Microphone s_mic[2];

// What is plugged into slot 0 (A) or 1 (B): config.h gcSlotA / gcSlotB (0 nothing, 1 memory
// card, 2 microphone), for GameCube games (a Wii game has no slots). A card alone in slot B
// keeps its saves in "Card A", as one in slot A does: moving the card to slot B to make room
// for a microphone in A keeps the saves; with cards in both, slot B's are in "Card B".
int SlotDevice(int slot)
{
    if (!g_isGameCube) return 0;
    return std::clamp(slot == 0 ? g_config.gcSlotA : g_config.gcSlotB, 0, 2);
}

struct Channel
{
    uint32_t csr = 0;
    uint32_t mar = 0;
    uint32_t len = 0;
    uint32_t cr = 0;
    uint32_t data = 0;
};

Channel s_ch[3];

// the slots' cards, opened on first use (the disc, and with it the game ID, is known by then)
void OpenCardsNow()
{
    if (s_cardOpened || !g_isGameCube) return;
    s_cardOpened = true;
    std::string id((const char*)Disc_Header(), 6);
    const std::filesystem::path dir = std::filesystem::path(IOS_NandRoot()) / "memcard";
    const bool cardA = SlotDevice(0) == 1, cardB = SlotDevice(1) == 1;
    if (cardA) s_cardA.Open(id, dir);
    if (cardB)
    {
        s_cardB.slotName = "B";
        s_cardB.Open(id, dir, cardA ? "Card B" : "Card A", &s_ipl.sram[4 + 0x14 + 12]);
    }
    if (cardA || cardB)
        Sched_AddPollHook([] {
            s_cardA.FlushSoon();
            s_cardB.FlushSoon();
        });
    for (int slot = 0; slot < 2; slot++)
        if (SlotDevice(slot) == 2)
        {
            s_mic[slot].slot = slot;
            LOG_INFO("EXI: a GameCube Microphone in slot {}", "AB"[slot]);
        }
    if (s_evtMic < 0) s_evtMic = Sched_RegisterEvent("EXI microphone", [](uint64_t, int64_t) { UpdateInterrupts(); });
    // a card's erase or page write finishing (MemoryCard::CmdDoneLater): ready, and its interrupt
    if (cardA && s_cardA.doneEvent < 0)
        s_cardA.doneEvent = Sched_RegisterEvent("memory card A done", [](uint64_t, int64_t) {
            s_cardA.CmdDone();
            UpdateInterrupts();
        });
    if (cardB && s_cardB.doneEvent < 0)
        s_cardB.doneEvent = Sched_RegisterEvent("memory card B done", [](uint64_t, int64_t) {
            s_cardB.CmdDone();
            UpdateInterrupts();
        });
}

// The device plugged into a slot (nullptr: nothing)
EXIDevice* SlotDev(int slot)
{
    OpenCardsNow();
    switch (SlotDevice(slot))
    {
    case 1: return slot == 0 ? &s_cardA : &s_cardB;
    case 2: return &s_mic[slot];
    default: return nullptr;
    }
}

void OpenCards() { OpenCardsNow(); }

EXIDevice* SelectedDevice(int ch)
{
    uint32_t cs = (s_ch[ch].csr >> 7) & 7;
    if (ch == 0 && cs == 2) return &s_ipl;
    if (ch < 2 && cs == 1) return SlotDev(ch);
    return nullptr;
}

void UpdateInterrupts()
{
    bool any = false;
    for (int i = 0; i < 3; i++)
    {
        Channel& c = s_ch[i];
        // EXIINT: the device in the slot asks for attention (a memory card that finished an
        // erase or write, a microphone with a ring of samples)
        if (i < 2)
            if (EXIDevice* d = SlotDev(i); d && d->InterruptSet()) c.csr |= 2;
        if (((c.csr & 2) && (c.csr & 1)) || ((c.csr & 8) && (c.csr & 4)) || ((c.csr & 0x800) && (c.csr & 0x400)))
            any = true;
    }
    PI_SetInterrupt(INT_CAUSE_EXI, any);
}
}   // namespace

uint32_t EXI_Read32(uint32_t off)
{
    int ch = off / 0x14;
    uint32_t reg = off % 0x14;
    if (ch > 2) return 0;
    Channel& c = s_ch[ch];
    switch (reg)
    {
    case 0x00:
    {
        uint32_t v = c.csr & ~0x1000u;
        // EXT: a device is plugged into the slot
        if (ch < 2 && SlotDevice(ch) != 0) v |= 0x1000;
        return v;
    }
    case 0x04: return c.mar;
    case 0x08: return c.len;
    case 0x0C: return c.cr;
    case 0x10: return c.data;
    }
    return 0;
}

void EXI_Write32(uint32_t off, uint32_t v)
{
    int ch = off / 0x14;
    uint32_t reg = off % 0x14;
    if (ch > 2) return;
    Channel& c = s_ch[ch];
    switch (reg)
    {
    case 0x00:
    {
        EXIDevice* oldDev = SelectedDevice(ch);
        // interrupt status bits are write-1-to-clear
        uint32_t clear = v & (2 | 8 | 0x800);
        c.csr = (c.csr & ~clear & (2 | 8 | 0x800)) | (v & ~(2u | 8u | 0x800u));
        // (a card's interrupt is over once the game clears it)
        if (ch < 2 && (clear & 2) && SlotDevice(ch) == 1) (ch == 0 ? s_cardA : s_cardB).interrupt = false;
        EXIDevice* newDev = SelectedDevice(ch);
        if (oldDev != newDev)
        {
            if (oldDev) oldDev->SetCS(false);
            if (newDev) newDev->SetCS(true);
        }
        UpdateInterrupts();
        break;
    }
    // (the Wii's EXI DMA also reaches MEM2 at 0x10000000: masking to 0x03FFFFE0 sent those
    // transfers into MEM1 instead)
    case 0x04: c.mar = v & 0x1FFFFFE0; break;
    case 0x08: c.len = v & 0x03FFFFE0; break;
    case 0x10: c.data = v; break;
    case 0x0C:
    {
        c.cr = v;
        if (!(v & 1)) break;
        EXIDevice* dev = SelectedDevice(ch);
        uint32_t rw = (v >> 2) & 3;   // 0 read, 1 write, 2 read-write
        if (v & 2)
        {
            // DMA
            if (!PhysRangeOk(c.mar, c.len))
            {
                // outside RAM: nothing to read or write there (Xenoblade crashed the program
                // here); the transfer still completes, as the hardware's would
                static int warned = 0;
                if (warned++ < 4)
                    LOG_WARN("EXI{}: DMA of {:x} bytes at {:08x} is outside RAM: skipped", ch, c.len, c.mar);
            }
            else if (dev && dev->BlockDMA())
            {
                if (rw == 0) dev->DMARead(c.mar, c.len);
                else if (rw == 1) dev->DMAWrite(c.mar, c.len);
            }
            else
            {
                uint8_t* p = PhysPtr(c.mar);
                for (uint32_t i = 0; i < c.len; i++)
                {
                    uint8_t b = (rw == 1) ? p[i] : 0;
                    if (dev) dev->TransferByte(b);
                    else b = 0xFF;
                    if (rw == 0) p[i] = b;
                }
            }
        }
        else
        {
            // immediate: 1-4 bytes through the data register
            uint32_t n = ((v >> 4) & 3) + 1;
            uint32_t out = 0;
            for (uint32_t i = 0; i < n; i++)
            {
                uint8_t b = (uint8_t)(c.data >> (24 - 8 * i));
                if (dev) dev->TransferByte(b);
                else b = 0xFF;
                out |= (uint32_t)b << (24 - 8 * i);
            }
            if (rw != 1)
                c.data = out;
        }
        c.cr &= ~1u;
        c.csr |= 8;   // transfer complete
        UpdateInterrupts();
        break;
    }
    }
}

void EXI_Init()
{
    // SRAM defaults (from Dolphin): checksum, OOBE done, stereo
    uint8_t* s = s_ipl.sram;
    memset(s, 0, sizeof(s_ipl.sram));
    s[4] = 0x00; s[5] = 0x2C; s[6] = 0xFF; s[7] = 0xD0;
    s[0x17] = 0x20 | 0x08 | 0x04;   // flags: OOBE done, stereo
    memcpy(s + 0x18, "DOLPHINSLOTA", 12);
    memcpy(s + 0x24, "DOLPHINSLOTB", 12);
    s[0x3E] = 0x6E; s[0x3F] = 0x6D;
}
