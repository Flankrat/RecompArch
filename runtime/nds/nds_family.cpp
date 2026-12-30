// SPDX-License-Identifier: GPL-3.0-or-later
// nds_family.cpp: see nds_family.h
//
// Both screens go to the host as one picture, the upper one above the lower one, and a pointer on
// the lower half is the finger. Once the host takes screens one by one (family.h's set_screens,
// on its way), it lays them out itself and this file hands them over separately.
#include "nds_family.h"
#include "platform/save_file.h"
#include "platform/save_rest.h"
#include "nds_console.h"
#include "nds_file.h"
#include "nds_game_library.h"
#include "nds_platform.h"
#include "nds_save.h"
#include "nds_settings.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using SteadyClock = std::chrono::steady_clock;

namespace
{
constexpr const char* kGameFile = "game.nds";   // in the installed game's folder
constexpr uint32_t kSaveFirstPictures = 1200, kSaveBusyPictures = 300;   // a save memory the game never leaves alone is written after 20 seconds
                                                                         // (a large save can take longer than five), then every five
constexpr uint32_t kUnclearPictures = 90;       // so long the kind of save memory may stay unclear at a later start, unsaid
constexpr int kStick = 14000;                   // a little under half way

fs::path FromUtf8(const char* s)
{
    const std::string t = s ? s : "";
    return fs::path(std::u8string(t.begin(), t.end()));
}
std::string ToUtf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return { u.begin(), u.end() };
}
// False: it can't be read whole (a folder of that name, a bad disk). Never throws
bool ReadFile(const fs::path& p, std::vector<uint8_t>& data)
{
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return false;
    const auto size = fs::file_size(p, ec);
    if (ec || size > (1u << 30)) return false;
    data.resize((size_t)size);
    std::ifstream f(p, std::ios::binary);
    f.read((char*)data.data(), (std::streamsize)size);   // (read() turns an error of the system into f.bad())
    return f.good() && (uint64_t)f.gcount() == size;
}
// The game's file, straight into the memory the console keeps it in. False: it can't be read, or why says what it is
bool ReadGame(const fs::path& p, NdsFileData& data, std::string& why)
{
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return false;
    const auto size = fs::file_size(p, ec);
    if (ec || size == 0) return false;
    if (size > nds_file::kLargest)
    {
        why = "This file is larger than any Nintendo DS game (512 MB).";
        return false;
    }
    data = NdsFileData::Make((size_t)size);
    std::ifstream f(p, std::ios::binary);
    f.read((char*)data.bytes.get(), (std::streamsize)size);
    return f.good() && (uint64_t)f.gcount() == size;
}
// Whole or not at all, and a link stays one (platform/save_file.h). A save that another program blocks stays beside the old one, and
// Open puts it in its place (keep; not for the notes and the copies)
bool WriteFile(const fs::path& p, const std::vector<uint8_t>& data, std::string* why = nullptr, const SaveFileOptions& options = {})
{
    return SaveFile_Replace(p, data, why, options);
}

// The file as it is, kept beside it under today's date and time: ZRAE.sav.2026-12-22_23-41-05. Once: when
// such a copy with these contents exists already, that one will do
bool KeepCopy(const fs::path& of, const std::vector<uint8_t>& data, fs::path& copy)
{
    std::error_code ec;
    const std::string start = ToUtf8(of.filename()) + ".";
    std::vector<uint8_t> old;
    for (fs::directory_iterator it(of.parent_path(), ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string name = ToUtf8(it->path().filename());
        if (SaveFile_IsHelper(it->path())) continue;   // (its name may begin like a date, and it doesn't stay)
        if (name.size() <= start.size() || name.compare(0, start.size(), start) != 0 || name[start.size()] < '0' || name[start.size()] > '9') continue;
        std::error_code sizeError;
        if (it->file_size(sizeError) == data.size() && !sizeError && ReadFile(it->path(), old) && old == data) return copy = it->path(), true;
    }
    const std::time_t now = std::time(nullptr);
    std::tm t{};
#ifdef _WIN32
    localtime_s(&t, &now);
#else
    localtime_r(&now, &t);
#endif
    char when[32];
    std::strftime(when, sizeof(when), "%Y-%m-%d_%H-%M-%S", &t);
    for (int n = 1; n < 100; n++)
    {
        copy = of;
        copy += "." + (n == 1 ? std::string(when) : std::string(when) + "_" + std::to_string(n));
        const bool there = fs::exists(fs::symlink_status(copy, ec));
        if (!there) return WriteFile(copy, data);
    }
    return false;
}

NdsConsole::Clock Now()
{
    // (tests: RECOMP_NDS_CLOCK=fixed starts every run at the same moment)
    if (const char* v = std::getenv("RECOMP_NDS_CLOCK"); v && !std::strcmp(v, "fixed")) return {};
    const std::time_t now = std::time(nullptr);
    std::tm t{};
#ifdef _WIN32
    localtime_s(&t, &now);
#else
    localtime_r(&now, &t);
#endif
    return { t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec };
}

uint32_t Buttons(const RaPad& p)
{
    if (!p.connected) return 0;
    const auto held = [&](unsigned bit) { return (p.buttons & bit) != 0; };
    uint32_t b = 0;
    if (held(0x0001) || p.ly > kStick) b |= NdsConsole::kUp;
    if (held(0x0002) || p.ly < -kStick) b |= NdsConsole::kDown;
    if (held(0x0004) || p.lx < -kStick) b |= NdsConsole::kLeft;
    if (held(0x0008) || p.lx > kStick) b |= NdsConsole::kRight;
    if (held(0x0010)) b |= NdsConsole::kStart;
    if (held(0x0020)) b |= NdsConsole::kSelect;
    if (held(0x0100) || p.lt > 100) b |= NdsConsole::kL;
    if (held(0x0200) || p.rt > 100) b |= NdsConsole::kR;
    if (held(0x1000)) b |= NdsConsole::kA;   // by name; the hub's mapping can turn them round
    if (held(0x2000)) b |= NdsConsole::kB;
    if (held(0x4000)) b |= NdsConsole::kX;
    if (held(0x8000)) b |= NdsConsole::kY;
    // (the console's cross can't press both sides at once; some games go wrong when a keyboard does)
    for (const uint32_t both : { NdsConsole::kLeft | NdsConsole::kRight, NdsConsole::kUp | NdsConsole::kDown })
        if ((b & both) == both) b &= ~both;
    return b;
}

// melonDS's log lines go to the host of the game that is open (HardwareLog below). Once that game is over
// they mustn't: the host may have let its table go (a test's host, a hub that opens the next game anew)
void DetachLog(const RaHost* host);

// (its own type, not a second "struct RaGame": the gc_wii family and others define theirs)
struct Game
{
    const RaHost* host = nullptr;
    std::unique_ptr<NdsGameLibrary> code;   // the game's compiled code, if it is built (before the console, which runs it)
    std::unique_ptr<NdsConsole> console;
    fs::path saveFile, notesFile;       // ZRAE.sav, and ZRAE.sav.notes: what nds_save.h's Notes() is about
    fs::path backups;                   // the game's save_backups folder: for a save that isn't through at the end
    std::vector<uint8_t> loadedSave;    // what saveFile held when it was last read or written
    std::vector<uint8_t> ownSave;       // what RecompArch last wrote to saveFile; empty: what is there isn't known to be its own
    std::vector<uint8_t> startNotes;    // notesFile at the start, until it has been copied
    std::vector<uint8_t> dropped;       // notes with what the game wrote after misreading its save, until they are on the disk
    int kindChanges = 0, restarts = 0;

    std::mutex lock;   // the console: held while a picture is made
    std::condition_variable wake;
    std::atomic<bool> paused{ false }, stopping{ false }, resetWanted{ false }, running{ false };
    bool finished = false, saveFailed = false, saveUnknown = false, saveLost = false, toldUnknown = false, toldLost = false, stoppedSaid = false;
    std::string why;                    // why the save couldn't be written
    std::thread::id player;             // the thread in Play(), while it is there
    SaveWatch watch{ kSaveFirstPictures, kSaveBusyPictures };   // when the save is written
    SavePatience patience;
    uint64_t stopAfter = 0;
    uint32_t waited = 0;                // pictures with a save that isn't clear
    bool laterStart = false;            // a new game's, going on from the notes alone
    bool fast = false;

    void Log(RaLogLevel level, const std::string& text) const
    {
        if (host->log) host->log(host, level, "nds", text.c_str());
    }
    void Notice(const std::string& text, RaNoticeKind kind = RA_NOTICE_WARNING) const
    {
        if (host->notice) host->notice(host, kind, "Nintendo DS", text.c_str());
    }

    // False: a copy that is due couldn't be made, or the save couldn't be written; then what is there is untouched
    bool WriteBoth()
    {
        const SaveWriting writing;   // (the copies, the notes and the save: platform/save_gate.h)
        std::vector<uint8_t> data = console->Save(), disk, notes;
        std::error_code ec;
        fs::path copy;
        const bool there = fs::exists(saveFile, ec);
        if (ec || (there && !ReadFile(saveFile, disk))) return false;
        const bool newKind = kindChanges != console->SaveKindChanges();
        if (newKind && !startNotes.empty() && !KeepCopy(notesFile, startNotes, copy)) return false;
        if (newKind) startNotes.clear();
        if (std::vector<uint8_t> d = console->SaveDropped(); !d.empty()) dropped = std::move(d);
        if (!dropped.empty())
        {
            if (!KeepCopy(notesFile, dropped, copy)) return false;
            dropped.clear();
            Log(RA_LOG_INFO, "what the game saved after misreading its save is kept as " + ToUtf8(copy.filename()));
        }
        if (!startNotes.empty() && console->SaveDoubtful())
        {
            // The game saves over what an earlier start left, and it isn't certain that it could read that
            if (!KeepCopy(notesFile, NdsSaveChip::Alone(startNotes), copy)) return false;
            startNotes.clear();
            const std::string name = ToUtf8(copy.filename());
            Log(RA_LOG_WARN, "the kind of save memory isn't certain and the game saves over what it saved before: that is kept as " + name);
            Notice("RecompArch isn't certain which save memory this game has. If the game didn't find its save this time: what it had saved is kept as " + name +
                   ". To go back to it, close the game, remove " + ToUtf8(saveFile.filename()) + ", name that file " + ToUtf8(notesFile.filename()) + ", and choose the kind in the game's Properties > Settings, at Save memory.");
        }
        if (!data.empty() && data != disk)
        {
            // Not RecompArch's own (brought from elsewhere, or changed by something else while the game runs),
            // or its own from when it took the save memory for another kind: kept
            if (!disk.empty() && (newKind || disk != ownSave))
            {
                if (!KeepCopy(saveFile, disk, copy)) return false;
                Log(RA_LOG_INFO, "the save that was there is kept as " + ToUtf8(copy.filename()));
                if (newKind)
                    Notice("This game's save memory is of another kind than it seemed. Its save has been written anew, and the earlier one is kept as " + ToUtf8(copy.filename()) + ".");
                else if (!loadedSave.empty() && disk != loadedSave)
                    Notice("Something else changed this game's save while it was played. That save is kept as " + ToUtf8(copy.filename()) + ".");
            }
            // Ended between the save and its notes, RecompArch wouldn't know its own save again and would keep a copy of it, 32 MB each
            // time: where notes can be joined, they name the new save and the old one until the new one is there. (If they can't be written, the save goes on)
            if (console->SaveNotesJoin())
            {
                notes = console->SaveNotes(data, true);
                std::vector<uint8_t> both = notes;
                if (!disk.empty() && disk == ownSave)
                {
                    const std::vector<uint8_t> before = console->SaveNotes(disk, true);
                    both.insert(both.end(), before.begin(), before.end());
                }
                WriteFile(notesFile, both);
            }
            if (!WriteFile(saveFile, data, &why, { .keep = true, .wait_ms = patience.Wait(saveFailed) })) return false;
            if (disk.empty() && !console->SaveCertain()) SayGuess(data.size());
            disk = ownSave = loadedSave = std::move(data);
        }
        kindChanges = console->SaveKindChanges();
        // (after the save, and it says which save it belongs to: a crash in between costs the notes, not the save)
        if (notes.empty()) notes = console->SaveNotes(disk, !disk.empty() && disk == ownSave);
        saveLost = notes.empty();
        return saveLost || WriteFile(notesFile, notes, nullptr, { .wait_ms = patience.Wait(saveFailed) });
    }
    void WriteSave()
    {
        const uint64_t mark = console->SaveMark();
        const bool known = console->SaveKnown();
        if (saveFile.empty()) return;
        why = "is the disk full or the folder read-only?";
        if (!WriteBoth())
        {
            if (!saveFailed)   // (said once, tried again with the next change and at the end)
            {
                Log(RA_LOG_ERROR, "the save couldn't be written to " + ToUtf8(saveFile) + ": " + why);
                Notice("The game's save couldn't be written. The reason: " + why);
            }
            saveFailed = true;
            return;
        }
        watch.Written(mark);
        saveFailed = false;
        if (known && saveUnknown)
        {
            Log(RA_LOG_INFO, "how this game's save memory works is clear now: the save is written");
            if (toldUnknown) Notice("The game's save is recognised now and has been written.");
        }
        else if (!known)
        {
            if (!saveUnknown) Log(RA_LOG_WARN, "how this game's save memory works isn't clear yet: what it saves is kept in " + ToUtf8(notesFile.filename()));
            // (a new game's first start: a matter of a few saves, and nothing is there that could look wrong)
            if (!console->Save().empty() || laterStart) SayUnknown();
        }
        saveUnknown = !known;
        if (known || !saveLost || toldLost) return;
        toldLost = true;
        Notice("The game saves more than RecompArch can keep without knowing its save memory. Choose it in the game's Properties > Settings, at Save memory.");
    }
    // A new game's first save file, while another kind of save memory is still possible. A wrong guess can't be told from
    // a right one: records of 15 bytes on a 128 KB chip are, byte for byte, records of 16 bytes on one of 8 KB. So the
    // player hears it once. The notes hold every write until the kind is beyond doubt, for whatever a later start shows
    // and for any kind he chooses; what a game would write over them after misreading its save is kept too (WriteBoth)
    void SayGuess(size_t size)
    {
        const std::string text = size < 1024 ? std::to_string(size) + " bytes" : std::to_string(size >> 10) + " KB";
        Log(RA_LOG_INFO, "the save memory is taken for " + text + "; another kind isn't ruled out yet, all writes are kept in " + ToUtf8(notesFile.filename()));
        Notice("RecompArch takes this game's save memory for " + text + ", going by how it saves; it isn't certain yet. Beside the save it keeps everything as the game sent it, so that this can be put right. If the game doesn't find its save at the next start, close it before it saves again and choose the kind in its Properties > Settings, at Save memory.", RA_NOTICE_INFO);
    }
    void SayUnknown()
    {
        if (toldUnknown) return;
        toldUnknown = true;
        Notice("RecompArch can't tell yet which save memory this game has. The save file stays as it is, and new progress is kept beside it. If the game doesn't find its save, choose the kind in its Properties > Settings, at Save memory.");
    }
    void WatchSave()
    {
        if (console->SaveRestarts() != restarts)
        {
            restarts = console->SaveRestarts();
            Log(RA_LOG_INFO, "the save belongs to another kind of save memory than it seemed: console switched off and on");
            Notice("The game's save is of another kind than it seemed. The game starts again, so that it can read it.");
        }
        const uint64_t mark = console->SaveMark();
        watch.Look(mark, [&] { return console->Save(); });
        if (watch.Due(mark)) WriteSave();
        else if (saveUnknown && watch.Quiet() > SaveWatch::kQuiet && console->SaveKnown()) WriteSave();   // (the game has only read since)
        // (what it reads at its start is mostly enough to know; if it isn't, the player hears it)
        if (saveUnknown && !console->SaveKnown() && ++waited == kUnclearPictures) SayUnknown();
    }
    // The session or the console's run ends: the console runs on, unseen and silent, until the save is through. What is still being
    // written after two seconds isn't put over the good save. With the lock. False: that happened
    bool SettleSave()
    {
        if (saveFile.empty()) return true;
        patience.Ending();
        const SaveWatch::End end = watch.Rest([&] { return console->SaveMark(); }, [&] { return console->Save(); }, [&] {
            size_t pairs = 0;
            console->Run({});
            console->Sound(pairs);   // (taken, so that it doesn't pile up)
        }, patience.Left());
        if (end == SaveWatch::End::Unfinished)
        {
            Log(RA_LOG_WARN, "the game was still changing its save after two seconds: the last whole one stays");
            // (while the kind of save memory isn't known, the notes hold what the game wrote)
            const std::vector<uint8_t> data = console->Save();
            Notice(data.empty() ? SaveUnfinished_Keep(backups, notesFile, console->SaveNotes(loadedSave, !loadedSave.empty() && loadedSave == ownSave))
                                : SaveUnfinished_Keep(backups, saveFile, data));
            return false;
        }
        if (end == SaveWatch::End::Write || (saveUnknown && console->SaveKnown())) WriteSave();
        return true;
    }
    void Finish()   // (with the lock)
    {
        if (finished) return;
        finished = true;
        SettleSave();
    }

    NdsConsole::Input ReadInput() const
    {
        NdsConsole::Input in;
        RaPad pad = {};
        pad.struct_size = sizeof(pad);
        if (host->pad && host->pad(host, 0, &pad) == RA_OK) in.buttons = Buttons(pad);
        RaPointer p = {};
        p.struct_size = sizeof(p);
        if (host->pointer && host->pointer(host, 0, &p) == RA_OK && p.valid && (p.buttons & 1) && p.y < 0.0f && p.y >= -1.0f && p.x >= -1.0f && p.x <= 1.0f)
        {
            in.touching = true;
            in.touchX = (int)((p.x + 1.0f) * 0.5f * NdsConsole::kWidth);
            in.touchY = (int)(-p.y * NdsConsole::kScreenHeight);   // (y up, 0 between the screens)
        }
        return in;
    }

    void ShowAndPlay()
    {
        size_t pairs = 0;
        const int16_t* samples = console->Sound(pairs);
        if (pairs && host->audio_push)
        {
            RaAudioBlock b = {};
            b.struct_size = sizeof(b);
            b.format = RA_SAMPLES_S16;
            b.samples = samples;
            b.frames = (uint32_t)pairs;
            b.channels = 2;
            b.rate = NdsConsole::kSoundRate;
            host->audio_push(host, &b);
        }
        RaFrame f = {};
        f.struct_size = sizeof(f);
        f.kind = RA_FRAME_CPU_BGRA8;
        f.width = NdsConsole::kWidth;
        f.height = NdsConsole::kHeight;
        f.pixels = console->Picture();
        f.pitch = NdsConsole::kWidth * 4;
        f.done_us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(SteadyClock::now().time_since_epoch()).count();
        if (host->present) host->present(host, &f);
    }

    void Play()
    {
        const auto step = std::chrono::duration_cast<SteadyClock::duration>(std::chrono::duration<double>(1.0 / NdsConsole::kPicturesPerSecond));
        auto due = SteadyClock::now();
        uint64_t pictures = 0;
        {
            std::lock_guard g(lock);
            player = std::this_thread::get_id();
        }
        running = true;
        while (!stopping)
        {
            if (paused)
            {
                std::unique_lock g(lock);
                wake.wait(g, [&] { return !paused || stopping; });
                due = SteadyClock::now();
                continue;
            }
            const NdsConsole::Input in = ReadInput();
            {
                std::lock_guard g(lock);
                if (stopping) break;
                if (resetWanted.exchange(false))
                {
                    if (!SettleSave())
                    {
                        // (the half save stays in the console's memory, and the game's next save will go over the file with it)
                        std::vector<uint8_t> disk;
                        fs::path copy;
                        if (ReadFile(saveFile, disk) && KeepCopy(saveFile, disk, copy)) Log(RA_LOG_INFO, "the last whole save is kept as " + ToUtf8(copy.filename()));
                        watch.Begin(console->SaveMark());
                    }
                    if (stopping) break;
                    patience.GoesOn();
                    console->Reset();
                    stoppedSaid = false;
                    Log(RA_LOG_INFO, "reset");
                }
                console->Run(in);
                ShowAndPlay();
                WatchSave();
                if (const char* why = console->Stopped(); why && !stoppedSaid)
                {
                    stoppedSaid = true;
                    Log(RA_LOG_WARN, std::string("stopped: ") + why);
                    Notice(std::string("The console stopped: ") + why + ".");
                }
            }
            if (stopAfter && ++pictures >= stopAfter) break;
            if (fast) continue;
            // the console's own speed; after a stall (a busy PC, a debugger) on from now, never a chase
            due += step;
            const auto now = SteadyClock::now();
            if (now > due + std::chrono::milliseconds(100)) due = now;
            else std::this_thread::sleep_until(due);
        }
        {
            std::lock_guard g(lock);
            Finish();
            player = {};
            running = false;
            DetachLog(host);
        }
        wake.notify_all();
    }
};

Game* Of(RaGame* g) { return reinterpret_cast<Game*>(g); }

std::atomic<const RaHost*> s_logHost{ nullptr };
void HardwareLog(int level, const char* text)
{
    const RaHost* host = s_logHost;
    if (host && host->log) host->log(host, level >= 3 ? RA_LOG_ERROR : level == 2 ? RA_LOG_WARN : RA_LOG_INFO, "nds", text);
}
void DetachLog(const RaHost* host)
{
    s_logHost.compare_exchange_strong(host, nullptr);   // (only if it is still that game's host)
}

int Probe(const RaHost*, const RaGameInfo* info)
{
    return (info->console && !std::strcmp(info->console, "nds")) || (info->core && !std::strcmp(info->core, "core_nds"));
}

RaGame* Open(const RaHost* host, const RaGameInfo* info, char* err, size_t errSize)
{
    bool logging = false;   // (melonDS's lines go to this host from the console's start on)
    const auto fail = [&](const std::string& why) -> RaGame* {
        if (err && errSize) std::snprintf(err, errSize, "%s", why.c_str());
        if (logging) DetachLog(host);
        return nullptr;
    };
    // (the hub's installer keeps a small console's game as rom.bin: runtime/install/rom_games.h kRetroGameFile)
    const fs::path dir = FromUtf8(info->install_dir), installed = dir / kGameFile;
    std::error_code found;
    const fs::path file = info->disc_image && *info->disc_image ? FromUtf8(info->disc_image)
                          : fs::exists(installed, found) ? installed : dir / "rom.bin";
    NdsFileData rom;
    std::string notPlayable;
    if (!ReadGame(file, rom, notPlayable)) return fail(notPlayable.empty() ? "The game file can't be read: " + ToUtf8(file) : notPlayable);

    auto g = std::make_unique<Game>();
    g->host = host;
    char folder[2048] = {};
    if (host->path && host->path(host, RA_PATH_SAVES, folder, sizeof(folder)) == RA_OK)
    {
        const std::string id = info->game_id && *info->game_id ? info->game_id : "game";
        g->saveFile = FromUtf8(folder) / FromUtf8((id + ".sav").c_str());
        g->notesFile = FromUtf8(folder) / FromUtf8((id + ".sav.notes").c_str());
        const bool own = host->path(host, RA_PATH_GAME, folder, sizeof(folder)) == RA_OK && *folder;
        g->backups = (own ? FromUtf8(folder) : dir) / "save_backups";
    }
    std::error_code ec;
    std::vector<uint8_t> save;
    std::string recovered;   // what became of a save that another program blocked last time
    if (!g->saveFile.empty())
        for (const SaveFileFound& s : SaveFile_Recover(g->saveFile))
        {
            if (s.state == SaveFileFound::Waiting) return fail("Another program has the game's save open: " + ToUtf8(g->saveFile) + ". Close it and start the game again; the newer save is kept beside it.");
            recovered = s.state == SaveFileFound::Restored ? "Another program had the game's save open last time. The newer save it kept from its place is used now."
                                                        : "A save couldn't be put in its place last time, and the game's save was changed since. The changed one is used; the other is now " + ToUtf8(s.file);
        }
    const bool saved = !g->saveFile.empty() && fs::exists(g->saveFile, ec);
    // (not knowing isn't "there is none": the game would start afresh and later write over what is there)
    if (ec) return fail("The game's save can't be looked for: " + ToUtf8(g->saveFile) + " (" + ec.message() + ")");
    if (saved)
    {
        // (an unreadable save would be replaced by an empty one the first time the game saves)
        if (!ReadFile(g->saveFile, save)) return fail("The game's save can't be read: " + ToUtf8(g->saveFile));
        g->loadedSave = save;
        if (save.empty()) return fail("The game's save is empty (0 bytes). To start without a save, remove this file: " + ToUtf8(g->saveFile));
    }
    // (without the notes, or with damaged ones, the save alone says what kind it is)
    if (!g->notesFile.empty() && fs::exists(g->notesFile, ec) && !ReadFile(g->notesFile, g->startNotes)) g->startNotes.clear();
    const size_t saveSize = NdsSetting_SaveSize(host);
    s_logHost = host;
    logging = true;
    NdsPlatform_SetLog(HardwareLog);
    // The game's code compiled ahead of time, when the player has asked for it and the hub has built it (tools/build_rom_code.py
    // --core core_nds). Else, or when it is for another version of this program, the game is played interpreted, all the same
    std::string error, codeNote;
    const std::string library = info->game_code_lib ? info->game_code_lib : "";
    const bool wanted = NdsSetting_Compiled(host), built = wanted && !library.empty() && fs::exists(FromUtf8(library.c_str()), ec);
    if (built) g->code = NdsGameLibrary::Load(library, codeNote);
    g->console = NdsConsole::Open(std::move(rom), save, Now(), error, g->startNotes, saveSize, g->code ? g->code->Module() : nullptr);
    if (!g->console) return fail(error);
    const NdsConsole::Notes notes = g->console->NotesTaken();
    if (notes == NdsConsole::Notes::UsedAndOwn) g->ownSave = save;
    // (the player has chosen another kind than the save was written for: that one is kept, though it is RecompArch's own)
    if (saveSize && g->console->Save() != save) g->ownSave.clear();
    if (g->console->SaveNotesJoin()) g->startNotes.clear();   // (they only say whose the save is: nothing in them to keep)
    if (notes == NdsConsole::Notes::None && !g->startNotes.empty())
    {
        // (the save was replaced since, or the player has chosen another kind; what a game saved may be in there alone)
        fs::path copy;
        if (!KeepCopy(g->notesFile, g->startNotes, copy)) return fail("The notes about the game's save can't be copied: " + ToUtf8(g->notesFile) + ". Is the disk full or the folder read-only?");
        g->Log(RA_LOG_INFO, "notes about another save are kept as " + ToUtf8(copy.filename()));
        g->startNotes.clear();
    }
    if (!recovered.empty()) g->Log(RA_LOG_WARN, recovered), g->Notice(recovered);
    g->watch.Begin(g->console->SaveMark());
    if (const std::vector<uint8_t> now = g->console->Save(); g->console->SaveKnown() && !now.empty() && now != save) g->watch.Want();   // (known only now: written soon)
    g->saveUnknown = !g->console->SaveKnown();
    g->laterStart = g->saveUnknown && save.empty();
    if (g->saveUnknown && !g->laterStart) g->SayUnknown();
    if (!save.empty()) g->Log(RA_LOG_INFO, "save loaded: " + ToUtf8(g->saveFile.filename()) + " (" + std::to_string(save.size()) + " bytes)");
    if (g->code) g->Log(RA_LOG_INFO, "processors: the game's compiled code, where it is the game's code now; interpreted elsewhere");
    else if (!built) g->Log(RA_LOG_INFO, wanted ? "processors: interpreted (the game's code isn't built)" : "processors: interpreted (as its settings say)");
    else g->Log(RA_LOG_WARN, "processors: interpreted: " + codeNote);   // (a library that is there and can't be used: build it again)
    if (const char* v = std::getenv("RECOMP_NDS_PICTURES")) g->stopAfter = std::strtoull(v, nullptr, 10);   // tests
    if (const char* v = std::getenv("RECOMP_NDS_FAST")) g->fast = v[0] == '1';                               // tests
    return reinterpret_cast<RaGame*>(g.release());
}

int Start(RaGame* g)
{
    Of(g)->Play();
    return RA_OK;
}
int Pause(RaGame* g, int paused)
{
    {
        std::lock_guard l(Of(g)->lock);
        Of(g)->paused = paused != 0;
    }
    Of(g)->wake.notify_all();
    return RA_OK;
}
RaRunState State(RaGame* g)
{
    const Game* s = Of(g);
    return s->stopping ? RA_STATE_STOPPING : s->paused ? RA_STATE_PAUSED : s->running ? RA_STATE_RUNNING : RA_STATE_STARTING;
}
int Reset(RaGame* g)
{
    Of(g)->resetWanted = true;
    return RA_OK;
}
// Returns once the save is written: the host ends the process right after this. The console's own thread does it (Play), because it may
// have to run on for that; here only when that thread isn't there
int Stop(RaGame* game)
{
    Game* g = Of(game);
    g->stopping = true;
    std::unique_lock l(g->lock);
    g->wake.notify_all();
    if (g->player == std::this_thread::get_id()) return RA_OK;   // (called by the host's own functions: it ends after this picture)
    if (g->player == std::thread::id()) return g->Finish(), RA_OK;
    return g->wake.wait_for(l, std::chrono::seconds(10), [&] { return g->player == std::thread::id(); }) ? RA_OK : RA_ERR_FAILED;
}

constexpr RaFamily MakeFamily()
{
    RaFamily f = {};
    f.struct_size = sizeof(RaFamily);
    f.abi = RA_FAMILY_ABI;
    f.id = "nds";
    f.name = "Nintendo DS";
    f.probe = Probe;
    f.open = Open;
    f.start = Start;
    f.pause = Pause;
    f.state = State;
    f.settings = kNdsSettings;
    f.setting_count = (uint32_t)std::size(kNdsSettings);
    f.reset = Reset;
    f.stop = Stop;
    return f;
}
constexpr RaFamily kFamily = MakeFamily();
}   // namespace

const RaFamily* Nds_Family(uint32_t hostAbi) { return hostAbi == RA_FAMILY_ABI ? &kFamily : nullptr; }
