// SPDX-License-Identifier: GPL-3.0-or-later
// retro_family.cpp: see retro_family.h. Uses only the host's table and the C++ library, so the
// same code runs in the hub, in a game's own program and in the tests (a made-up host).
#include "retro/retro_family.h"
#include "platform/library_check.h"

#include "platform/save_file.h"
#include "platform/save_rest.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include "platform/quiet_load.h"
#else
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

const char* const kRetroMissedFile = "missed_code.txt";

// RetroConsole's key function (see retro_family.h): its type information is made here only
RetroConsole::~RetroConsole() = default;

namespace
{
fs::path FromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string ToUtf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return { u.begin(), u.end() };
}

void* LoadCode(const fs::path& file)
{
    if (!LibraryFile_Problem(file).empty()) return nullptr;   // (Linux' loader takes one cut short without a word: library_check.h)
#ifdef _WIN32
    return (void*)Platform_LoadLibraryQuiet(file.c_str());   // (no "Bad Image" box: quiet_load.h)
#else
    return dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}
void* CodeSymbol(void* library, const char* name)
{
#ifdef _WIN32
    return (void*)GetProcAddress((HMODULE)library, name);
#else
    return dlsym(library, name);
#endif
}

std::vector<uint8_t> ReadFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
}

// Written beside it first, so a crash or a full disk never leaves half a save. keep (may be empty): where the old file goes,
// instead of being replaced. The new file is then named after it (keep + ".new"), so that FinishCutOffWrite() can tell which old
// save belongs to a write that was cut off. Every step is checked: the close (where a full disk shows, since the stream hands over
// its last bytes only then), the size, the sync to the disk, the renames. On any failure the new file is removed, so none is left
// that could later be taken for the save. One exception: when the last rename fails and the old save can't be moved back either,
// there is no save under its own name, only the pair <keep> and <keep>.new. Then the .new stays (it is whole and on the disk), so
// that FinishCutOffWrite() puts the old save back at the next start; removing it would leave <keep> alone, which reads as "the
// player deleted the save". *pairLeft is set then, so the caller can say so.
// The usual case, without keep, is platform/save_file.h's: a save that another program blocks stays beside the old one, for LoadSave.
// why: a sentence for the player. wait(): how long (ms) such a program is waited for now
template <class Wait>
bool WriteFile(const fs::path& p, const std::vector<uint8_t>& data, const fs::path& keep, bool& pairLeft, std::string& why, Wait wait)
{
    using save_file_detail::Rename;   // (tried again while another program has the file open)
    const SaveWriting writing;        // (with keep it is several steps, and between two of them no save has its own name: platform/save_gate.h)
    pairLeft = false;
    if (keep.empty()) return SaveFile_Replace(p, data, &why, { .keep = true, .wait_ms = wait() });
    why = "is the disk full or the folder read-only?";
    fs::path tmp = keep;
    tmp += ".new";
    // tests only (for the other case: g_saveFileFailClose and -Rename): "close" or "rename" fail on purpose; "rename+back" fails the
    // last rename and also moving the old save back
    const char* fault = std::getenv("RECOMP_RETRO_SAVE_FAULT");
    const auto planted = [&](const char* step) { return fault && !std::strcmp(fault, step); };
    const auto fail = [&] {
        std::error_code gone;
        fs::remove(tmp, gone);   // (no cut .new file is left beside the save)
        return false;
    };
    std::error_code ec;
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write((const char*)data.data(), (std::streamsize)data.size());
        f.flush();
        f.close();   // (the close can still fail, on a network drive or a quota: checked, not left to the destructor)
        if (f.fail() || planted("close") || fs::file_size(tmp, ec) != data.size() || ec) return fail();
    }
    if (save_file_detail::FlushClosed(tmp, wait())) return fail();
    if (Rename(p, keep, wait())) return fail();
    if (planted("rename") || planted("rename+back")) ec = std::make_error_code(std::errc::io_error);
    else ec = Rename(tmp, p, wait());
    if (ec)
    {
        std::error_code back = planted("rename+back") ? std::make_error_code(std::errc::io_error) : Rename(keep, p, 1000);   // (not hurried: no save lies under its name)
        if (!back) return fail();
        pairLeft = true;   // (no save under its name now: keep the pair whole, FinishCutOffWrite() brings the old one back next time)
        return false;
    }
    save_file_detail::FlushFolder(p.parent_path());
    return true;
}

constexpr int kBackups = 5;            // as GameCube / Wii saves (save_backup.h)
// A save memory the game never leaves alone is written after 20 seconds, then every five. (A long save looks the same at first: a large
// flash chip or a PlayStation's card takes more than five, and what is written earlier is half of it)
constexpr uint32_t kSaveFirstPictures = 1200, kSaveBusyPictures = 300;
}   // namespace

struct RaGame
{
    const RetroFamilyDef* def = nullptr;
    const RaHost* host = nullptr;
    RetroGame game;                          // (before the console: members go in reverse order, so the
    std::unique_ptr<RetroConsole> console;   // console is gone before the game file it may point into)
    fs::path folder, saveFile, backups;

    std::mutex lock;                   // the console: held while a picture is made
    std::condition_variable wake;
    std::atomic<bool> paused{ false }, stopping{ false }, resetWanted{ false }, settingsChanged{ false };
    std::atomic<bool> running{ false }, finished{ false };
    bool backedUp = false, saveFailed = false, backupFailed = false;
    bool saveUnread = false;           // there is a save, but it couldn't be read: it stays as it is
    SaveWatch watch{ kSaveFirstPictures, kSaveBusyPictures };   // when the save is written
    SavePatience patience;
    std::vector<uint8_t> good;         // the last whole save: what the file holds
    std::thread::id player;            // the thread in Play(), while it is there
    uint64_t stopAfter = 0;            // tests: RECOMP_RETRO_PICTURES
    bool fast = false;                 // tests: RECOMP_RETRO_FAST: no waiting for real time

    void Log(RaLogLevel level, const std::string& text) const { host->log(host, level, def->id, text.c_str()); }
    void Notice(RaNoticeKind kind, const std::string& text) const
    {
        if (host->notice) host->notice(host, kind, def->name, text.c_str());
    }

    fs::path HostPath(RaPathKind kind) const
    {
        char buf[2048] = {};
        return host->path && host->path(host, kind, buf, sizeof(buf)) == RA_OK ? FromUtf8(buf) : fs::path();
    }

    // ---- saves
    // WriteFile() with keep moves the old save away (to <save>.before_<time>) and then the new one (<save>.before_<time>.new) into its
    // place. A crash between the two leaves no save, but both files under their other names: the old one comes back (the new one may
    // not be whole on the disk). Only that pair counts. An old save without its own .new beside it was kept on purpose (no backup could
    // be made), and a player who deleted the save meant it. Any other .new was left by a crash before the old save was touched: it is
    // never used, so it is removed (WriteFile() removes its own on every failure it sees)
    void FinishCutOffWrite()
    {
        if (saveFile.empty()) return;
        std::error_code ec;
        const std::string name = ToUtf8(saveFile.filename()), stem = name + ".before_";
        std::vector<fs::path> leftovers, olds;
        for (const auto& e : fs::directory_iterator(saveFile.parent_path(), ec))
        {
            const std::string n = ToUtf8(e.path().filename());
            if (n.starts_with(name + ".") && n.ends_with(".new")) leftovers.push_back(e.path());
            else if (n.starts_with(stem)) olds.push_back(e.path());
        }
        // The newest old save (by the time in its name) that has its own .new beside it. Only such a pair is a cut-off write: an old
        // save without one was kept on purpose. Looking at the newest .before_ alone isn't enough: the names are local time, so after
        // the clock was put back (or a time zone change) a kept-on-purpose file can carry a later name than the crash pair
        fs::path old;
        for (const fs::path& o : olds)
        {
            fs::path pair = o;
            pair += ".new";
            if (std::find(leftovers.begin(), leftovers.end(), pair) != leftovers.end() && ToUtf8(o.filename()) > ToUtf8(old.filename())) old = o;
        }
        fs::path fresh = old;
        fresh += ".new";
        if (!old.empty() && !fs::exists(saveFile, ec) && fs::exists(fresh, ec))
        {
            fs::rename(old, saveFile, ec);
            if (ec) return Log(RA_LOG_ERROR, "the old save couldn't be put back: " + ToUtf8(old));   // (the .new stays while it isn't)
            Log(RA_LOG_WARN, "writing the save was cut off last time: " + ToUtf8(old.filename()) + " is the save again");
            Notice(RA_NOTICE_WARNING, "The last write of the game's save was cut off. The save from before it is used.");
        }
        for (const fs::path& f : leftovers)
        {
            fs::remove(f, ec);
            if (f != fresh) Log(RA_LOG_INFO, "removed what a cut-off write left: " + ToUtf8(f.filename()));
        }
    }
    // A save of another kind of memory than the game has now (RetroConsole::SaveFits) is never cut or written over: it waits beside the
    // save as <save>.kept_<its size>_bytes, and is the save again when the game has a memory of that size again
    fs::path KeptAside(size_t size) const
    {
        fs::path p = saveFile;
        return p += std::format(".kept_{}_bytes", size);
    }
    bool PutAside(size_t size, size_t now)
    {
        std::error_code ec;
        const fs::path to = KeptAside(size);
        fs::path older = to;   // (one that waits there already, if a file was copied in since, makes room: the newest comes back)
        for (int n = 2; fs::exists(older, ec); n++) older = KeptAside(size) += std::format("_{}", n);
        if ((older != to && save_file_detail::Rename(to, older, 1000)) || save_file_detail::Rename(saveFile, to, 1000))
        {
            Log(RA_LOG_ERROR, "a save that doesn't fit couldn't be put aside, so nothing is written: " + ToUtf8(saveFile));
            return false;
        }
        save_file_detail::FlushFolder(saveFile.parent_path());
        const std::string text = std::format("The game's save has {} bytes, but its save memory is set to {} bytes. The save is kept as {}, and the game "
                                             "starts without it. With the right kind of save memory set, it comes back by itself.",
                                             size, now, ToUtf8(to.filename()));
        Log(RA_LOG_WARN, text);
        Notice(RA_NOTICE_WARNING, text);
        return true;
    }
    // No save lies under its name: the one that was put aside, if it is of the memory's size now
    void TakeKept(size_t now)
    {
        std::error_code ec;
        const fs::path from = KeptAside(now);
        if (fs::exists(saveFile, ec) || !fs::exists(from, ec)) return;
        if (save_file_detail::Rename(from, saveFile, 1000))
        {
            saveUnread = true;   // (a new save would take its name)
            Log(RA_LOG_ERROR, "the save that was put aside couldn't be brought back: " + ToUtf8(from));
            Notice(RA_NOTICE_WARNING, "The game's save, which was put aside, couldn't be brought back: another program may be using it. Nothing is "
                                      "saved this time. Close that program and start the game again.");
            return;
        }
        save_file_detail::FlushFolder(saveFile.parent_path());
        Log(RA_LOG_INFO, "the save that was put aside is used again: " + ToUtf8(from.filename()));
        Notice(RA_NOTICE_INFO, "The game's save that was put aside is used again.");
    }
    void LoadSave()
    {
        FinishCutOffWrite();
        const std::vector<uint8_t> have = console->SaveRead();
        watch.Begin(console->SaveMark());
        good = have;
        if (have.empty()) return;
        // (a save that couldn't take its place last time, because another program had the old one open)
        fs::path from = saveFile;
        for (const SaveFileFound& s : SaveFile_Recover(saveFile))
        {
            if (s.state == SaveFileFound::Waiting) from = s.file;
            const std::string text = s.state == SaveFileFound::NotUsed
                                         ? "A save couldn't be put in its place last time, and the game's save was changed since. The changed one is used; the other is now " + ToUtf8(s.file)
                                         : "Another program had the game's save open last time. The newer save it kept from its place is used now.";
            Log(RA_LOG_WARN, text);
            Notice(RA_NOTICE_WARNING, text);
        }
        TakeKept(have.size());
        if (saveUnread) return;
        std::vector<uint8_t> data;
        bool there = false;
        bool read = SaveFile_Read(from, data, &there);
        if (read && !data.empty() && !console->SaveFits(data))
        {
            // (one that still waits for its place beside a blocked save stays there: nothing is moved then)
            if (from != saveFile || !PutAside(data.size(), have.size()))
            {
                saveUnread = true;
                Notice(RA_NOTICE_WARNING, "The game's save doesn't fit the kind of save memory that is set, and it couldn't be put aside: another "
                                          "program may be using it. It is left as it is, and nothing is saved this time.");
                return;
            }
            TakeKept(have.size());
            if (saveUnread) return;
            data.clear();
            read = SaveFile_Read(from, data, &there);
        }
        if (!read && there)
        {
            saveUnread = true;
            Log(RA_LOG_ERROR, "the save can't be read, so it isn't written either: " + ToUtf8(saveFile));
            Notice(RA_NOTICE_WARNING, "The game's save can't be read: another program may be using it. It is left as it is, and nothing "
                                      "is saved this time. Close that program and start the game again.");
            return;
        }
        if (data.empty()) return;
        console->SaveWrite(data);
        watch.Begin(console->SaveMark());
        if (from != saveFile) watch.Want();   // (it still has to get there)
        good = std::move(data);
        Log(RA_LOG_INFO, std::format("save loaded: {} ({} bytes)", ToUtf8(saveFile.filename()), good.size()));
    }
    // The file as it was before this session first changes it, the newest few kept. When no copy can be made, the
    // answer is a name to keep the old file itself under
    fs::path BackUp()
    {
        std::error_code ec;
        if (backedUp) return {};
        if (!fs::exists(saveFile, ec))
        {
            backedUp = true;   // (this session makes it: nothing of an earlier one to keep)
            return {};
        }
        fs::create_directories(backups, ec);
        char when[32] = {};
        const std::time_t now = std::time(nullptr);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &now);
#else
        localtime_r(&now, &tm);
#endif
        std::strftime(when, sizeof(when), "%Y%m%d_%H%M%S", &tm);
        const std::string stem = ToUtf8(saveFile.stem()) + "_";
        fs::copy_file(saveFile, backups / FromUtf8(stem + when + ".sav"), fs::copy_options::overwrite_existing, ec);
        if (ec)
        {
            if (!backupFailed)   // (said once)
            {
                Log(RA_LOG_WARN, "the save's backup couldn't be written: " + ec.message());
                Notice(RA_NOTICE_WARNING, "No backup of the game's save could be made; the old save is kept beside the new one. "
                                          "Is the disk full or the folder read-only?");
            }
            backupFailed = true;
            fs::path keep = saveFile;
            keep += std::string(".before_") + when;
            return keep;
        }
        backedUp = true;
        // (the backups of another kind of save memory aren't pushed out by this one's)
        std::vector<fs::path> old;
        for (const auto& e : fs::directory_iterator(backups, ec))
            if (std::error_code no; e.is_regular_file(no) && ToUtf8(e.path().filename()).starts_with(stem) && console->SaveFits(ReadFile(e.path()))) old.push_back(e.path());
        std::sort(old.begin(), old.end());
        for (size_t i = 0; i + kBackups < old.size(); i++) fs::remove(old[i], ec);
        return {};
    }
    void WriteSave()
    {
        std::vector<uint8_t> data = console->SaveRead();
        const uint64_t mark = console->SaveMark();
        if (data.empty() || saveFile.empty() || saveUnread) return;
        const fs::path keep = BackUp();
        bool pairLeft = false;
        std::string why;
        if (WriteFile(saveFile, data, keep, pairLeft, why, [&] { return patience.Wait(saveFailed); }))   // (the game stands still meanwhile)
        {
            backedUp = true;   // (what this session writes from now on may replace its own)
            watch.Written(mark);
            good = std::move(data);
            saveFailed = false;
            return;
        }
        if (pairLeft)   // (said every time: the save isn't under its own name until the next start)
        {
            Log(RA_LOG_ERROR, "the new save couldn't replace the old one, and the old one couldn't be put back: it is " + ToUtf8(keep) +
                                  " (and the new one beside it, " + ToUtf8(keep.filename()) + ".new); the next start puts the old save back");
            Notice(RA_NOTICE_WARNING, "The game's save couldn't be written, and the old save is under another name for now. Start the "
                                      "game again to get it back; don't delete files in the save folder meanwhile.");
        }
        if (!saveFailed)   // (said once, tried again with the next change and at the end)
        {
            Log(RA_LOG_ERROR, "the save couldn't be written to " + ToUtf8(saveFile) + ": " + why);
            Notice(RA_NOTICE_WARNING, "The game's save couldn't be written. The reason: " + why);
        }
        saveFailed = true;
    }
    // The session or the console's run ends: the console runs on, unseen and silent, until the save is through. What is still being
    // written after two seconds isn't put over the good save. With the lock. False: that happened
    bool SettleSave()
    {
        if (saveFile.empty() || saveUnread) return true;
        patience.Ending();
        RaPad none[kRetroMaxPads] = {};
        for (RaPad& p : none) p.struct_size = sizeof(RaPad), p.connected = 1;
        const SaveWatch::End end = watch.Rest([&] { return console->SaveMark(); }, [&] { return console->SaveRead(); }, [&] {
            console->Run(none, std::min(console->Pads(), kRetroMaxPads));
            console->Sound();   // (taken, so that it doesn't pile up)
        }, patience.Left());
        if (end == SaveWatch::End::Write) WriteSave();
        if (end != SaveWatch::End::Unfinished) return true;
        Log(RA_LOG_WARN, "the game was still changing its save after two seconds: the last whole one stays");
        Notice(RA_NOTICE_WARNING, SaveUnfinished_Keep(backups, saveFile, console->SaveRead()));
        return false;
    }

    // The game is over: what has to be kept
    void Finish()
    {
        if (finished.exchange(true)) return;
        SettleSave();
        for (RetroCode* c : console->Code())
            if (retro_code_missed_count(c))
            {
                const int added = retro_code_write_missed(c, ToUtf8(folder / kRetroMissedFile).c_str());
                if (added > 0) Log(RA_LOG_INFO, std::format("{} places ran that weren't compiled: the next build has them", added));
                if (added < 0) Log(RA_LOG_WARN, "the list of code that wasn't compiled couldn't be written to " + ToUtf8(folder / kRetroMissedFile));
            }
        const RetroCounts n = console->Counts();
        const double all = (double)(n.compiled + n.missed_rom + n.missed_ram + n.events);
        if (all > 0)
            Log(RA_LOG_INFO, std::format("instructions: {:.2f} % compiled, {:.2f} % interpreted from the cartridge, {:.2f} % from RAM, "
                                         "{:.2f} % at events", 100 * n.compiled / all, 100 * n.missed_rom / all,
                                         100 * n.missed_ram / all, 100 * n.events / all));
    }

    void Play()
    {
        const auto step = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / console->PicturesPerSecond()));
        auto due = Clock::now();
        uint16_t motor[kRetroMaxPads] = {};
        uint64_t pictures = 0;
        {
            std::lock_guard g(lock);
            player = std::this_thread::get_id();
        }
        const auto still = [&] {   // no motor goes on while nothing is played
            for (uint32_t p = 0; p < std::min(console->Pads(), kRetroMaxPads); p++)
            {
                if (motor[p] && host->rumble) host->rumble(host, p, 0, 0);
                motor[p] = 0;
            }
        };
        running = true;
        while (!stopping)
        {
            if (paused)
            {
                std::unique_lock g(lock);
                still();
                wake.wait(g, [&] { return !paused || stopping; });
                due = Clock::now();
                continue;
            }
            RaPad pads[kRetroMaxPads] = {};
            const uint32_t count = std::min(console->Pads(), kRetroMaxPads);
            for (uint32_t p = 0; p < count; p++)
            {
                pads[p].struct_size = sizeof(RaPad);
                if (!host->pad || host->pad(host, p, &pads[p]) != RA_OK) pads[p] = RaPad{};
            }
            {
                std::lock_guard g(lock);
                if (stopping) break;
                if (settingsChanged.exchange(false)) console->ApplySettings(game);
                if (resetWanted.exchange(false))
                {
                    if (!SettleSave())   // (what is half there would go over the good save later on)
                    {
                        console->SaveWrite(good);
                        watch.Begin(console->SaveMark());
                    }
                    if (stopping) break;   // (with what is left of the two seconds)
                    patience.GoesOn();
                    console->Reset();
                    Log(RA_LOG_INFO, "reset");
                }
                console->Run(pads, count);
                const RetroSound sound = console->Sound();
                if (sound.pairs)
                {
                    RaAudioBlock b = {};
                    b.struct_size = sizeof(b);
                    b.format = RA_SAMPLES_S16;
                    b.samples = sound.samples;
                    b.frames = (uint32_t)sound.pairs;
                    b.channels = 2;
                    b.rate = sound.rate;
                    host->audio_push(host, &b);
                }
                const RetroPicture pic = console->Picture();
                RaFrame f = {};
                f.struct_size = sizeof(f);
                f.kind = RA_FRAME_CPU_BGRA8;
                f.width = pic.width;
                f.height = pic.height;
                f.aspect = pic.aspect;
                f.pixels = pic.pixels;
                f.pitch = (pic.pitch ? pic.pitch : pic.width) * 4;
                host->present(host, &f);
                const uint64_t mark = console->SaveMark();
                watch.Look(mark, [&] { return console->SaveRead(); });
                if (watch.Due(mark)) WriteSave();
            }
            for (uint32_t p = 0; p < count; p++)
            {
                const uint16_t want = (uint16_t)(std::clamp(console->Rumble(p), 0.0, 1.0) * 65535);
                if (want != motor[p] && host->rumble) host->rumble(host, p, want, want);
                motor[p] = want;
            }
            pictures++;
            if (stopAfter && pictures >= stopAfter) break;
            if (fast) continue;
            // the console's own speed; after a stall (a busy PC, a debugger) on from now, never a chase
            due += step;
            const auto now = Clock::now();
            if (now > due + std::chrono::milliseconds(100)) due = now;
            else std::this_thread::sleep_until(due);
        }
        still();
        {
            std::lock_guard g(lock);
            Finish();
            player = {};
            running = false;
        }
        wake.notify_all();
    }
};

std::string RetroGame::Setting(const char* key) const
{
    const char* v = host && host->setting ? host->setting(host, (std::string(family) + "." + key).c_str()) : nullptr;
    return v ? v : "";
}

RaGame* RetroFamily_Open(const RetroFamilyDef& def, const RaHost* host, const RaGameInfo* info, char* err, size_t errSize)
{
    auto fail = [&](const std::string& why) -> RaGame* {
        std::snprintf(err, errSize, "%s", why.c_str());
        return nullptr;
    };
    auto g = std::make_unique<RaGame>();
    g->def = &def;
    g->host = host;
    g->game.host = host;
    g->game.family = def.id;
    g->game.symbol = CodeSymbol;
    const fs::path file = FromUtf8(info->install_dir ? info->install_dir : "") / kRetroGameFile;
    const fs::path image = FromUtf8(info->disc_image ? info->disc_image : "");
    // (a one-file game's is the install's own rom.bin; a disc's image may have that name too, in the install's image/)
    if (def.discs && !image.empty() && image.lexically_normal() != file.lexically_normal()) g->game.image = image;
    else g->game.file = ReadFile(file);
    if (g->game.image.empty() && g->game.file.empty()) return fail("The game file can't be read: " + ToUtf8(file));
    std::string note;
    const std::string library = info->game_code_lib ? info->game_code_lib : "";
    std::error_code ec;
    if (library.empty() || !fs::exists(FromUtf8(library), ec)) note = "the game's code isn't built";
    else if (!(g->game.library = LoadCode(FromUtf8(library)))) note = "the game's code library can't be loaded; build it again";
    g->folder = g->HostPath(RA_PATH_GAME);
    if (g->folder.empty()) g->folder = file.parent_path();
    const fs::path saves = g->HostPath(RA_PATH_SAVES);
    g->saveFile = (saves.empty() ? g->folder : saves) / (g->folder.filename().empty() ? fs::path("game.sav") : fs::path(g->folder.filename()) += ".sav");
    g->backups = g->folder / "save_backups";
    g->console = def.make();
    std::string error, why;
    if (!g->console->Open(g->game, error, why)) return fail(error);
    if (note.empty()) note = why;
    if (!note.empty())
    {
        g->Log(RA_LOG_WARN, "interpreted: " + note);
        g->Notice(RA_NOTICE_WARNING, "Playing without its compiled code: " + note + ".");
    }
    g->console->ApplySettings(g->game);
    g->LoadSave();
    if (const char* v = std::getenv("RECOMP_RETRO_PICTURES")) g->stopAfter = std::strtoull(v, nullptr, 10);
    if (const char* v = std::getenv("RECOMP_RETRO_FAST")) g->fast = v[0] == '1';
    return g.release();
}

int RetroFamily_Start(RaGame* g)
{
    g->Play();
    return RA_OK;
}
int RetroFamily_Pause(RaGame* g, int paused)
{
    {
        std::lock_guard l(g->lock);
        g->paused = paused != 0;
    }
    g->wake.notify_all();
    return RA_OK;
}
RaRunState RetroFamily_State(RaGame* g)
{
    return g->stopping ? RA_STATE_STOPPING : g->paused ? RA_STATE_PAUSED : g->running ? RA_STATE_RUNNING : RA_STATE_STARTING;
}
int RetroFamily_Reset(RaGame* g)
{
    g->resetWanted = true;
    return RA_OK;
}
int RetroFamily_ApplySettings(RaGame* g)
{
    g->settingsChanged = true;
    return RA_OK;
}
// Returns once the save is written: the host ends the process right after this. The console's own thread does it (Play), because it may
// have to run on for that; here only when that thread isn't there
int RetroFamily_Stop(RaGame* g)
{
    g->stopping = true;
    std::unique_lock l(g->lock);
    g->wake.notify_all();
    if (g->player == std::this_thread::get_id()) return RA_OK;   // (called by the host's own functions: it ends after this picture)
    if (g->player == std::thread::id()) return g->Finish(), RA_OK;
    return g->wake.wait_for(l, std::chrono::seconds(10), [&] { return g->player == std::thread::id(); }) ? RA_OK : RA_ERR_FAILED;
}
void RetroFamily_Close(RaGame* g)
{
    if (!g) return;
    {
        std::lock_guard l(g->lock);
        g->Finish();   // (does nothing when stop or the end of start already did it)
    }
    delete g;          // the console goes with it (its destructor closes the emulator it holds)
}
int RetroFamily_Status(RaGame* g, char* out, size_t outSize)
{
    std::unique_lock l(g->lock, std::try_to_lock);
    if (!l) return RA_ERR_UNSUPPORTED;   // (busy: next time)
    const RetroCounts n = g->console->Counts();
    const uint64_t all = n.compiled + n.missed_rom + n.missed_ram + n.events;
    if (!all) return RA_ERR_UNSUPPORTED;
    std::snprintf(out, outSize, "compiled %.1f %%", 100.0 * (double)n.compiled / (double)all);
    return RA_OK;
}
