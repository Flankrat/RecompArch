// SPDX-License-Identifier: GPL-3.0-or-later
// nds_family.cpp: see nds_family.h
//
// Both screens go to the host as one picture, the upper one above the lower one, and a pointer on
// the lower half is the finger. Once the host takes screens one by one (family.h's set_screens,
// on its way), it lays them out itself and this file hands them over separately.
#include "nds_family.h"
#include "nds_console.h"
#include "nds_platform.h"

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
constexpr uint32_t kSaveQuietPictures = 30;     // a save is written once the game has left it alone this long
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
// Written beside it first, so a crash or a full disk never leaves half a save. A link stays one: the
// file it leads to is replaced
bool WriteFile(fs::path p, const std::vector<uint8_t>& data)
{
    std::error_code ec;
    if (fs::is_symlink(p, ec))
    {
        p = fs::canonical(p, ec);
        if (ec) return false;
    }
    fs::path tmp = p;
    tmp += ".new";
    bool written;
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write((const char*)data.data(), (std::streamsize)data.size());
        written = (bool)f.flush();
    }
    if (written) fs::rename(tmp, p, ec);   // (replaces the old one)
    if (written && !ec) return true;
    fs::remove(tmp, ec);                   // (half a file would only take the last free space)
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

// (its own type, not a second "struct RaGame": the gc_wii family and others define theirs)
struct Game
{
    const RaHost* host = nullptr;
    std::unique_ptr<NdsConsole> console;
    fs::path saveFile;
    std::vector<uint8_t> firstSave;   // what was in it at the start, until KeepFirst() has seen to it

    std::mutex lock;   // the console: held while a picture is made
    std::condition_variable wake;
    std::atomic<bool> paused{ false }, stopping{ false }, resetWanted{ false }, running{ false };
    bool finished = false, saveFailed = false, saveUnknown = false, stoppedSaid = false;
    uint64_t savedMark = 0, seenMark = 0, stopAfter = 0;
    uint32_t quiet = 0;
    bool fast = false;

    void Log(RaLogLevel level, const std::string& text) const
    {
        if (host->log) host->log(host, level, "nds", text.c_str());
    }
    void Notice(const std::string& text) const
    {
        if (host->notice) host->notice(host, RA_NOTICE_WARNING, "Nintendo DS", text.c_str());
    }

    // The save as it was before RecompArch first wrote to it, once: it may come from elsewhere
    bool KeepFirst()
    {
        if (firstSave.empty()) return true;
        fs::path copy = saveFile;
        copy += ".first";
        std::error_code ec;
        if (!fs::exists(copy, ec) && (ec || !WriteFile(copy, firstSave))) return false;
        firstSave.clear();
        return true;
    }
    void WriteSave()
    {
        const std::vector<uint8_t> data = console->Save();
        const uint64_t mark = console->SaveMark();
        if (data.empty() || saveFile.empty()) return;
        if (!console->SaveKnown())
        {
            if (!saveUnknown) Log(RA_LOG_WARN, "how this game's save memory works isn't clear yet: nothing is written to " + ToUtf8(saveFile));
            if (!saveUnknown) Notice("RecompArch can't tell yet how this game saves. Until it can, what you save is lost when you close the game. An older save stays as it is.");
            saveUnknown = true;
            return;
        }
        if (KeepFirst() && WriteFile(saveFile, data))
        {
            if (saveUnknown) Notice("The game's save is recognised now and has been written.");
            savedMark = mark;
            saveFailed = saveUnknown = false;
            return;
        }
        if (!saveFailed)   // (said once, tried again with the next change and at the end)
        {
            Log(RA_LOG_ERROR, "the save couldn't be written to " + ToUtf8(saveFile));
            Notice("The game's save couldn't be written. Is the disk full or the folder read-only?");
        }
        saveFailed = true;
    }
    void WatchSave()
    {
        const uint64_t mark = console->SaveMark();
        quiet = mark == seenMark ? quiet + 1 : 0;
        seenMark = mark;
        if (mark != savedMark && (quiet == kSaveQuietPictures || (saveUnknown && quiet > kSaveQuietPictures && console->SaveKnown()))) WriteSave();
    }
    void Finish()   // (with the lock)
    {
        if (finished) return;
        finished = true;
        if (console->SaveMark() != savedMark) WriteSave();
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
        std::lock_guard g(lock);
        Finish();
        running = false;
    }
};

Game* Of(RaGame* g) { return reinterpret_cast<Game*>(g); }

std::atomic<const RaHost*> s_logHost{ nullptr };
void HardwareLog(int level, const char* text)
{
    const RaHost* host = s_logHost;
    if (host && host->log) host->log(host, level >= 3 ? RA_LOG_ERROR : level == 2 ? RA_LOG_WARN : RA_LOG_INFO, "nds", text);
}

int Probe(const RaHost*, const RaGameInfo* info)
{
    return (info->console && !std::strcmp(info->console, "nds")) || (info->core && !std::strcmp(info->core, "core_nds"));
}

RaGame* Open(const RaHost* host, const RaGameInfo* info, char* err, size_t errSize)
{
    const auto fail = [&](const std::string& why) -> RaGame* {
        if (err && errSize) std::snprintf(err, errSize, "%s", why.c_str());
        return nullptr;
    };
    const fs::path file = info->disc_image && *info->disc_image ? FromUtf8(info->disc_image) : FromUtf8(info->install_dir) / kGameFile;
    std::vector<uint8_t> rom;
    if (!ReadFile(file, rom) || rom.empty()) return fail("The game file can't be read: " + ToUtf8(file));

    auto g = std::make_unique<Game>();
    g->host = host;
    char folder[2048] = {};
    if (host->path && host->path(host, RA_PATH_SAVES, folder, sizeof(folder)) == RA_OK)
    {
        const std::string id = info->game_id && *info->game_id ? info->game_id : "game";
        g->saveFile = FromUtf8(folder) / FromUtf8((id + ".sav").c_str());
    }
    std::error_code ec;
    std::vector<uint8_t> save;
    const bool saved = !g->saveFile.empty() && fs::exists(g->saveFile, ec);
    // (not knowing isn't "there is none": the game would start afresh and later write over what is there)
    if (ec) return fail("The game's save can't be looked for: " + ToUtf8(g->saveFile) + " (" + ec.message() + ")");
    if (saved)
    {
        // (an unreadable save would be replaced by an empty one the first time the game saves)
        if (!ReadFile(g->saveFile, save)) return fail("The game's save can't be read: " + ToUtf8(g->saveFile));
        if (save.empty()) return fail("The game's save is empty (0 bytes). To start without a save, remove this file: " + ToUtf8(g->saveFile));
        g->firstSave = save;
    }
    s_logHost = host;
    NdsPlatform_SetLog(HardwareLog);
    std::string error;
    g->console = NdsConsole::Open(rom, save, Now(), error);
    if (!g->console) return fail(error);
    g->savedMark = g->seenMark = g->console->SaveMark();
    if (!save.empty()) g->Log(RA_LOG_INFO, "save loaded: " + ToUtf8(g->saveFile.filename()) + " (" + std::to_string(save.size()) + " bytes)");
    g->Log(RA_LOG_INFO, "processors: interpreted");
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
int Stop(RaGame* g)
{
    {
        std::lock_guard l(Of(g)->lock);   // (the picture being made is finished first: a few milliseconds)
        Of(g)->stopping = true;
        Of(g)->Finish();                  // (the host ends the process right after this)
    }
    Of(g)->wake.notify_all();
    return RA_OK;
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
    f.reset = Reset;
    f.stop = Stop;
    return f;
}
constexpr RaFamily kFamily = MakeFamily();
}   // namespace

const RaFamily* Nds_Family(uint32_t hostAbi) { return hostAbi == RA_FAMILY_ABI ? &kFamily : nullptr; }
