// Copyright 2008 Dolphin Emulator Project
// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// The IPL device's byte protocol, chip select and clock update are ported from Dolphin's
// Core/HW/EXI/EXI_DeviceIPL.cpp, and the SRAM start values from Core/HW/Sram.cpp (both
// GPL-2.0-or-later). Modified for RecompArch: no boot ROM dump or Shift-JIS font (only the
// built-in Western font), the UART also ends a line on LF, the Wii RTC flags kept here, and
// the device sits behind RecompArch's own channel registers (written fresh), whose transfers
// complete at once.
//
// Expansion Interface. Each of a GameCube's two slots holds a memory card (kept as one .gci
// file per save, gci_folder.h), the GameCube's microphone, or is left empty, as config.h's
// gcSlotA and gcSlotB choose (Dolphin's settings SlotA and SlotB mean the same); the first
// slot is device 0 on the first channel and the second slot device 0 on the second, with the
// card modelled on Dolphin's CEXIMemoryCard and the microphone on its CEXIMic (both
// GPL-2.0-or-later). The first channel also carries the IPL device: the real-time clock,
// SRAM and the UART.
#include "hw.h"
#include "gci_folder.h"
#include "old_card.h"
#include "../save_backup.h"
#include "../audio/mic_in.h"
#include "../config.h"
#include "../dolphin_flags.h"
#include "../input/mapping.h"
#include "../input/gc_mapping.h"
#include "../ios/disc.h"
#include "../ios/ios.h"
#include "../platform/utf8_path.h"
#include "../cpu/cpu.h"
#include "../kernel/memory.h"
#include "../kernel/pause_gate.h"
#include "../kernel/scheduler.h"
#include "../log.h"
#include "../notices.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// Gives the clock as seconds elapsed in local time, counted from the start of the year 2000,
// which is the consoles' epoch
uint32_t EXI_RtcSeconds()
{
    const time_t now = time(nullptr);
    struct tm lt;
    localtime_s(&lt, &now);
    // (the local calendar time read back as if it were UTC: local seconds)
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

// The IPL device (channel 0, device 1): the boot ROM, SRAM with the real-time clock, the UART the
// game's debug text goes to, and the Wii's RTC flags. A transfer starts with a 4-byte command
// (bit 31 write, bits 6-30 the address); the bytes after it read or write from there on.
struct IPLDevice : EXIDevice
{
    uint32_t command = 0;
    uint32_t commandBytes = 0;   // how many of the command's bytes have come
    uint32_t cursor = 0;         // bytes moved since the command
    uint8_t sram[0x44] = {};
    uint8_t rtcFlagsByte = 0;    // the Wii RTC block's flags byte (0x840020)
    std::string uartLine;        // the game's UART text up to the end of the line

    void SetCS(bool) override
    {
        command = 0;
        commandBytes = 0;
        cursor = 0;
    }

    // the clock in SRAM's first four bytes, big-endian
    void UpdateRTC()
    {
        const uint32_t t = EXI_RtcSeconds();
        sram[0] = (uint8_t)(t >> 24);
        sram[1] = (uint8_t)(t >> 16);
        sram[2] = (uint8_t)(t >> 8);
        sram[3] = (uint8_t)t;
    }

    // a byte for the UART: CR or LF ends the line (logged), NUL is dropped. Each line is logged
    // as "[UART] " and its text, the form test scripts parse
    void UartWrite(uint8_t c)
    {
        if (c == '\r' || c == '\n')
        {
            if (!uartLine.empty()) LOG_INFO("[UART] {}", uartLine);
            uartLine.clear();
        }
        else if (c != 0)
            uartLine += (char)c;
    }

    void TransferByte(uint8_t& data) override
    {
        if (commandBytes < 4)
        {
            command = (command << 8) | data;
            data = 0xFF;
            if (++commandBytes == 4) UpdateRTC();   // (the clock as of the command)
            return;
        }
        const uint32_t address = (command >> 6) & 0x01FFFFFF;
        const bool write = (command >> 31) != 0;
        if (address < 0x200000)
        {
            // the boot ROM: only RecompArch's own Western font is there
            if (!write) data = RomByte(address + cursor++);
        }
        else if (address >= 0x800000 && address < 0x800044)
        {
            OpenCards();   // (the cards' flash IDs are part of SRAM)
            const uint32_t i = (address - 0x800000 + cursor++) % 0x44;
            if (write) sram[i] = data;
            else data = sram[i];
        }
        else if (address >= 0x800400 && address < 0x800450)
        {
            if (address == 0x800400)
            {
                if (write) UartWrite(data);
                else data = 0;   // (nothing queued: the UART takes bytes at once)
            }
        }
        else if (address >= 0x840000 && address < 0x840040)
        {
            if (address == 0x840020)
            {
                if (write) rtcFlagsByte = data;
                else data = rtcFlagsByte;
            }
        }
        else if (address >= 0xC00000 && address < 0xC00008)
        {
            if (address == 0xC00004 && write) UartWrite(data);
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
    // <ID>_A.raw.converted (kept, not deleted). With a card in both slots it is slot A's alone: slot B
    // took its saves too when A's couldn't be written yet. flashId: the slot's flash ID in SRAM.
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
        if (!folder.recovered.empty())
            Notice_Post(NoticeKind::Warning, "Save recovered", "Another program had a save open when the game last wrote it. The newer save is used now.");
        for (const fs::path& p : folder.notUsed)
            Notice_Post(NoticeKind::Warning, "Newer save kept",
                        "A save couldn't be put in its place last time because another program had it open, and the file there was changed "
                        "since. What the game had saved is now " + PathToUtf8(p));
        size_t fromFolder = files.size();

        std::vector<uint8_t> old(size, 0xFF);
        bool convert = false;
        if (!std::strcmp(cardFolder, "Card A") && oldCard.Open(memcardDir / (gameId + "_A.raw"), old, notes))
        {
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
            {
                notes.push_back(oldCard.Name() + " is not a formatted card; left as it is");
                oldCard.Ignore();
            }
        }

        data.assign(size, 0xFF);   // erased flash
        Format(flashId ? flashId : &s_ipl.sram[4 + 0x14]);
        gci::WriteCard(data.data(), size, files, notes, &folder.leftOut);
        if (convert)
        {
            folder.Sync(data.data(), size, notes);   // writes the card file's saves as .gci files
            for (const gci::File& f : files)          // and those that had no room on the card
                if (folder.leftOut.count(f.Key())) folder.Keep(f, notes);
            FinishConversion(notes, 1000);
            if (!oldCard.Moved())   // (the card file stays as it is until every save is written)
                notes.push_back("not all saves of " + oldCard.Name() +
                                " could be written to the folder yet; the file is left as it is, and they are tried again");
            DropRepeatedFailures(notes);
            TellNotWritten();
        }
        else FinishConversion(notes, 1000);   // (an earlier start couldn't rename it)
        LogNotes(notes);
        // (the log alone wouldn't tell the player why the game doesn't show a save that is there)
        if (!folder.leftOut.empty())
            Notice_Post(NoticeKind::Warning, "Memory card full",
                        std::to_string(folder.leftOut.size()) + (folder.leftOut.size() == 1 ? " save isn't" : " saves aren't") +
                            " on the card in slot " + slotName + ": it has no room. Nothing was deleted; the files are in " +
                            PathToUtf8(folder.dir));
        LOG_INFO("memory card: slot {} holds {} saves ({} from .gci files) in {}", slotName, files.size(), fromFolder,
                 PathToUtf8(folder.dir));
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
    // While the program ends: how long the console's clock has stood still since that write, by the PC's steady clock. (The console's
    // clock never goes back: when the PC's is set back it stands until that has caught up, and the half second would never pass)
    std::chrono::steady_clock::duration stillFor{};
    std::chrono::steady_clock::time_point lastPass{};
    std::atomic<bool> ending{ false };

    void Save(uint32_t, uint32_t)
    {
        lastWrite = Timebase_Now() | 1;
        stillFor = {};
        unwritten = true;
    }

    // For the thread that ends the program (EXI_FinishCardSaves); everything else here belongs to
    // the game's thread. unwritten: the game wrote to the card and FlushSoon hasn't written that
    // out. failed: the last try to write couldn't. tryAgain: asked for one more try now.
    std::atomic<bool> unwritten{ false }, failed{ false }, tryAgain{ false };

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

    // A save that could not be written (gci_folder.h notWritten: full disk, locked folder) is
    // tried again every few seconds while the game runs, and the player is told once per streak:
    // the save is only on the emulated card until a write works, and quitting would lose it.
    // The wait doubles with every failed try, from 5 s up to 60 s, so a disk that stays full doesn't
    // mean a write attempt (and its log lines) every 5 s for hours.
    uint64_t retryAt = 0;      // timebase of the next try after a failed write (0: none due)
    uint64_t retryWait = 0;    // the wait before that try (0: no failure in this streak yet)
    bool toldNotWritten = false;
    std::set<std::string> loggedFailures;   // "could not write" lines already logged in this streak

    // A save that keeps failing is logged once per streak, not at every try: the same line again
    // tells nothing new. (A new save, or a new reason, is still logged)
    void DropRepeatedFailures(std::vector<std::string>& notes)
    {
        std::erase_if(notes, [&](const std::string& n) {
            return n.starts_with("could not write ") && !loggedFailures.insert(n).second;
        });
    }

    // The old card file whose saves are being moved into the folder (Open), until every one of them
    // is written: only then is it renamed to .converted (old_card.h). Until then the next start reads
    // it again, so a save that still couldn't be written isn't lost by quitting. A rename that fails is
    // tried again after 5 s, 10 s and so on up to every 60 s (FlushSoon): the same waits as retryWait's.
    gci::OldCard oldCard;
    uint64_t renameAt = 0, renameWait = 0;

    void FinishConversion(std::vector<std::string>& notes, int waitMs = 0)
    {
        if (!oldCard.Moved() && (!folder.notWritten.empty() || !folder.notKept.empty())) return;
        renameAt = 0;
        if (oldCard.Finish(notes, waitMs)) return;
        renameWait = renameWait ? std::min<uint64_t>(renameWait * 2, 60 * TB_FREQ) : 5 * TB_FREQ;
        renameAt = Timebase_Now() + renameWait;
    }

    void TellNotWritten()
    {
        failed = !folder.notWritten.empty() || !folder.notKept.empty();
        if (!failed)
        {
            if (toldNotWritten)
                Notice_Post(NoticeKind::Info, "Saves written",
                            std::string("The memory card saves in slot ") + slotName + " are written to the disk now.");
            toldNotWritten = false;
            retryAt = 0;
            retryWait = 0;
            loggedFailures.clear();
            return;
        }
        retryWait = retryWait ? std::min<uint64_t>(retryWait * 2, 60 * TB_FREQ) : 5 * TB_FREQ;
        retryAt = Timebase_Now() + retryWait;
        if (toldNotWritten) return;
        toldNotWritten = true;
        Notice_Post(NoticeKind::Warning, "Save not written",
                    std::to_string(folder.notWritten.size()) +
                        (folder.notWritten.size() == 1 ? " save on the memory card in slot " : " saves on the memory card in slot ") +
                        slotName + " couldn't be written to " + PathToUtf8(folder.dir) +
                        ". Is the disk full, or the folder locked? The older files are kept as they were; RecompArch "
                        "keeps trying while the game runs. Don't quit the game before this is solved, or the new save is lost.");
    }

    // writes the saves out half a second after the game's last write to the card (runs on
    // every scheduler pass, kernel/scheduler.h)
    void FlushSoon()
    {
        if (!lastWrite && ((retryAt && Timebase_Now() >= retryAt) || tryAgain)) lastWrite = 1;   // (try the failed writes again)
        const uint64_t now = Timebase_Now();
        // (lastWrite is made odd, so it can be 1 more than now: that is no time at all, not a huge one. A clock further back than that
        // begins the half second anew: a write at once could be half a save)
        if (lastWrite > now + 1) lastWrite = now | 1;
        if (ending && lastWrite)
        {
            // (at most 10 ms for each look, so that a game that was held in between isn't taken for one that has rested)
            const auto pass = std::chrono::steady_clock::now();
            stillFor = now > lastWrite ? std::chrono::steady_clock::duration{} : stillFor + std::min<std::chrono::steady_clock::duration>(pass - lastPass, std::chrono::milliseconds(10));
            lastPass = pass;
        }
        if (lastWrite && ((now > lastWrite && now - lastWrite > TB_FREQ / 2) || stillFor > std::chrono::milliseconds(500)))
        {
            lastWrite = 0;
            stillFor = {};
            std::vector<std::string> notes;
            folder.setAside.clear();
            folder.Sync(data.data(), size, notes);
            FinishConversion(notes);   // (an old card file whose last saves are written now)
            DropRepeatedFailures(notes);
            LogNotes(notes);
            TellNotWritten();
            // (the player may want the older save back: say where it is)
            for (const std::filesystem::path& p : folder.setAside)
                Notice_Post(NoticeKind::Warning, "Older save kept",
                            "The game made a new save with the name of one that is in the folder but not on the card. The older one is now " +
                                PathToUtf8(p));
            unwritten = false;   // (last: the program may end the moment it reads this)
            tryAgain = false;
        }
        if (renameAt && Timebase_Now() >= renameAt)
        {
            std::vector<std::string> notes;
            FinishConversion(notes);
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

// An EXI channel's registers (0xCC006800 + 0x14 per channel)
struct Channel
{
    uint32_t csr = 0;    // status: interrupt bits and masks, clock, chip select
    uint32_t mar = 0;    // DMA address
    uint32_t len = 0;    // DMA length
    uint32_t cr = 0;     // control: start, DMA, read/write, immediate length
    uint32_t data = 0;   // immediate data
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

// The device a channel has selected (CSR bits 7-9: 1 device 0, 2 device 1, 4 device 2)
EXIDevice* SelectedDevice(int ch)
{
    const uint32_t cs = (s_ch[ch].csr >> 7) & 7;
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
        // each pending interrupt counts when its mask (the bit below it) is set
        const uint32_t csr = c.csr;
        if (((csr & 2) && (csr & 1)) || ((csr & 8) && (csr & 4)) || ((csr & 0x800) && (csr & 0x400))) any = true;
    }
    PI_SetInterrupt(INT_CAUSE_EXI, any);
}

// a DMA outside RAM: warned about a few times, then quietly
void WarnBadDma(int ch, uint32_t len, uint32_t addr)
{
    static int warned = 0;
    if (warned >= 4) return;
    warned++;
    LOG_WARN("EXI: channel {} DMA of {} bytes at {:08x} is outside RAM; nothing moved", ch, len, addr);
}

// A transfer the game started (CR TSTART): DMA or immediate, through the selected device. It
// completes at once.
void RunTransfer(int ch)
{
    Channel& c = s_ch[ch];
    EXIDevice* dev = SelectedDevice(ch);
    const uint32_t type = (c.cr >> 2) & 3;   // 0 read, 1 write, 2 read-write
    if (c.cr & 2)
    {
        if (!PhysRangeOk(c.mar, c.len))
            WarnBadDma(ch, c.len, c.mar);
        else if (dev && dev->BlockDMA())
        {
            if (type == 0) dev->DMARead(c.mar, c.len);
            else if (type == 1) dev->DMAWrite(c.mar, c.len);
        }
        else
        {
            uint8_t* p = PhysPtr(c.mar);
            for (uint32_t i = 0; i < c.len; i++)
            {
                uint8_t b = type == 1 ? p[i] : 0;
                if (dev) dev->TransferByte(b);
                else b = 0xFF;
                if (type == 0) p[i] = b;
            }
        }
    }
    else
    {
        // immediate: 1-4 bytes of DATA, most significant first
        const uint32_t n = ((c.cr >> 4) & 3) + 1;
        uint32_t result = 0;
        for (uint32_t i = 0; i < n; i++)
        {
            const int shift = 24 - 8 * (int)i;
            uint8_t b = (uint8_t)(c.data >> shift);
            if (dev) dev->TransferByte(b);
            else b = 0xFF;
            result |= (uint32_t)b << shift;
        }
        if (type != 1) c.data = result;
    }
    c.cr &= ~1u;    // done
    c.csr |= 8;     // TCINT
    UpdateInterrupts();
}
}   // namespace

uint32_t EXI_Read32(uint32_t off)
{
    const uint32_t ch = off / 0x14, reg = off % 0x14;
    if (ch > 2) return 0;
    const Channel& c = s_ch[ch];
    switch (reg)
    {
    case 0x00:
    {
        // EXT (bit 12): something is plugged into the slot
        const bool present = ch < 2 && SlotDevice((int)ch) != 0;
        return (c.csr & ~0x1000u) | (present ? 0x1000u : 0u);
    }
    case 0x04: return c.mar;
    case 0x08: return c.len;
    case 0x0C: return c.cr;
    case 0x10: return c.data;
    default: return 0;
    }
}

void EXI_Write32(uint32_t off, uint32_t v)
{
    const uint32_t ch = off / 0x14, reg = off % 0x14;
    if (ch > 2) return;
    Channel& c = s_ch[ch];
    switch (reg)
    {
    case 0x00:
    {
        EXIDevice* before = SelectedDevice((int)ch);
        // EXIINT, TCINT and EXTINT are write-1-to-clear; the rest takes the written value
        const uint32_t ints = 0x2u | 0x8u | 0x800u;
        const uint32_t kept = c.csr & ints & ~v;
        if ((v & 2) && ch < 2 && SlotDevice((int)ch) == 1) (ch == 0 ? s_cardA : s_cardB).interrupt = false;
        c.csr = (v & ~ints) | kept;
        EXIDevice* after = SelectedDevice((int)ch);
        if (before != after)
        {
            if (before) before->SetCS(false);
            if (after) after->SetCS(true);
        }
        UpdateInterrupts();
        break;
    }
    case 0x04: c.mar = v & 0x1FFFFFE0; break;
    case 0x08: c.len = v & 0x03FFFFE0; break;
    case 0x0C:
        c.cr = v;
        if (v & 1) RunTransfer((int)ch);
        break;
    case 0x10: c.data = v; break;
    default: break;
    }
}

// The write itself stays the game's thread's, in FlushSoon: only that thread may touch the card,
// and its half second without a write is the only sign that a save is complete. (The card's
// directory names a new save before the game has written its contents, so a card in the middle
// of a save looks whole.) So this only waits, and lets a paused game run for that moment: its
// clock stands still while it is held, and the half second would never pass. A slowed-down game
// (Game speed) goes on at its full speed: at 25 % the half second would take two real ones.
bool EXI_FinishCardSaves(uint32_t limitMs)
{
    using Clock = std::chrono::steady_clock;
    MemoryCard* const cards[] = { &s_cardA, &s_cardB };
    bool open = false;
    for (MemoryCard* c : cards)
    {
        if (c->failed) c->tryAgain = true;
        open |= c->unwritten || c->tryAgain;
    }
    if (!open) return true;   // (the usual case: no waiting, and a paused game stays paused)
    LOG_INFO("memory card: the game has just saved; writing that before the program ends");
    if (Timebase_Speed() < 100) Timebase_SetSpeed(100);
    g_pauseLifted = true;
    const Clock::time_point until = Clock::now() + std::chrono::milliseconds(limitMs);
    for (MemoryCard* c : cards) c->ending = true;
    for (MemoryCard* c : cards)
        while (c->unwritten || c->tryAgain)
        {
            if (Clock::now() >= until)
            {
                LOG_WARN("memory card: slot {}: not written after {} ms (is the game still saving?); its last changes are not "
                         "in the files, which stay as they were", c->slotName, limitMs);
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    return !s_cardA.failed && !s_cardB.failed;
}

void EXI_Init()
{
    // SRAM as Dolphin's template has it: checksums 0x002C/0xFFD0 (what its checksum fix gives
    // for these values), stereo and the out-of-box setup done, the slots' flash IDs, English
    std::memset(s_ipl.sram, 0, sizeof(s_ipl.sram));
    s_ipl.sram[4] = 0x00;
    s_ipl.sram[5] = 0x2C;
    s_ipl.sram[6] = 0xFF;
    s_ipl.sram[7] = 0xD0;
    s_ipl.sram[0x17] = 0x2C;
    std::memcpy(&s_ipl.sram[0x18], "DOLPHINSLOTA", 12);
    std::memcpy(&s_ipl.sram[0x24], "DOLPHINSLOTB", 12);
    s_ipl.sram[0x3E] = 0x6E;
    s_ipl.sram[0x3F] = 0x6D;
}
