// SPDX-License-Identifier: GPL-3.0-or-later
// The Wii U as a console family (../family/family.h): a library beside the program, which shows the
// pictures it makes and gives it the player's pad and settings. A game comes in one of two ways:
//   - as the player has it: disc_image is a .rpx (the hub's rom.bin) or the folder of a decrypted program (code, content,
//     meta), and game_code_lib the one library tools/cafe_library.py made of it. Its files are read from content beside code.
//   - as a folder made by tools/build_cafe_game.py (tests): disc_image is its cafe_image.bin (the game's memory at its start),
//     beside it cafe_code.dll / .so (its recompiled functions) and content
// Saves go where the program says.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "../family/family.h"
#include "../platform/utf8_path.h"
#include "cafe_library.h"
#include "cafe_life.h"
#include "cafe_loader.h"
#include "cafe_pad.h"
#include "cafe_program_file.h"
#include "cafe_screen.h"
#include "cafe_settings.h"
#include "cafe_sound.h"
#include "cafe_unfinished.h"

namespace fs = std::filesystem;

struct RaGame
{
    const RaHost* host = nullptr;
    cafe::GameSetup setup;
    std::atomic<bool> paused{ false }, over{ false }, stopping{ false };
    std::atomic<bool> running{ false };
    bool saved = false;              // under lock: the game is over and its saves are settled (GameSetup::saved)
    int stops = 0;                   // how many calls of Stop are at work
    std::mutex lock;
    std::condition_variable changed;
};

namespace
{
RaGame* s_game = nullptr;            // one per process
cafe::SoundMixer s_mixer;            // the television's sound and the GamePad's in one

void Say(RaLogLevel level, const std::string& text)
{
    if (s_game) s_game->host->log(s_game->host, level, "wiiu", text.c_str());
    else std::fprintf(stderr, "%s\n", text.c_str());
}
std::string Setting(const char* key)
{
    const char* value = s_game->host->setting(s_game->host, key);
    return value ? value : "";
}

// What stands in for the console's own files: console_files/wiiu beside this library (cmake/cafe.cmake)
fs::path ConsoleFiles()
{
    fs::path here;
#ifdef _WIN32
    HMODULE me = nullptr;
    std::vector<wchar_t> name(32768);
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (const wchar_t*)&ConsoleFiles, &me);
    if (!GetModuleFileNameW(me, name.data(), (DWORD)name.size())) return {};
    here = name.data();
#else
    Dl_info me{};
    if (!dladdr((const void*)&ConsoleFiles, &me) || !me.dli_fname) return {};
    here = fs::absolute(me.dli_fname);
#endif
    return here.parent_path() / "console_files" / "wiiu";
}

constexpr float kPadWidth = 854, kPadHeight = 480;

void ReadPad(const RaHost* host)
{
    static const struct { uint16_t host; uint32 pad; } kButtons[] = {
        // (by where they lie: the GamePad's A is on the right, where the host's pad has B)
        { 0x0001, cafe::kPadUp }, { 0x0002, cafe::kPadDown }, { 0x0004, cafe::kPadLeft }, { 0x0008, cafe::kPadRight },
        { 0x0010, cafe::kPadPlus }, { 0x0020, cafe::kPadMinus }, { 0x0040, cafe::kPadStickL }, { 0x0080, cafe::kPadStickR },
        { 0x0100, cafe::kPadL }, { 0x0200, cafe::kPadR }, { 0x0400, cafe::kPadHome },
        { 0x1000, cafe::kPadB }, { 0x2000, cafe::kPadA }, { 0x4000, cafe::kPadY }, { 0x8000, cafe::kPadX },
    };
    constexpr int kTriggerDown = 64;
    RaPad pad{};
    pad.struct_size = sizeof pad;
    cafe::PadState state;
    if (host->pad(host, 0, &pad) == RA_OK && pad.connected)
    {
        for (const auto& button : kButtons)
            if (pad.buttons & button.host) state.buttons |= button.pad;
        if (pad.lt > kTriggerDown) state.buttons |= cafe::kPadZL;
        if (pad.rt > kTriggerDown) state.buttons |= cafe::kPadZR;
        const auto stick = [](int16_t v) { return std::max(v / 32767.0f, -1.0f); };
        state.leftX = stick(pad.lx);
        state.leftY = stick(pad.ly);
        state.rightX = stick(pad.rx);
        state.rightY = stick(pad.ry);
    }
    RaPointer pointer{};
    pointer.struct_size = sizeof pointer;
    RaTouch touch{};
    touch.struct_size = sizeof touch;
    RaTouch* const touches[] = { &touch };
    if (RA_HAS_FIELD(RaHost, host, touch) && host->touch(host, (uint32_t)cafe::Screen::GamePad, touches, 1) > 0)
    {
        state.touched = true;
        state.touchX = touch.x / kPadWidth;
        state.touchY = touch.y / kPadHeight;
    }
    cafe::SetPad(state);
    static bool s_shaking = false;            // (only this thread reads the pad)
    if (const bool shakes = cafe::MotorRuns(); host->rumble && shakes != s_shaking)
    {
        s_shaking = shakes;
        host->rumble(host, 0, shakes ? 0xC000 : 0, shakes ? 0xC000 : 0);
    }
}

// Both screens' pictures go to the host, which shows them as the player wants (family/screens_host.h)
void ShowPictures(RaGame* game)
{
    const RaHost* host = game->host;
    const RaScreenInfo television{ sizeof(RaScreenInfo), 1280, 720, 0, 1, "Television" };
    const RaScreenInfo pad{ sizeof(RaScreenInfo), (uint32_t)kPadWidth, (uint32_t)kPadHeight, 1, 1, "GamePad" };
    const RaScreenInfo* const screens[] = { &television, &pad };
    const bool both = RA_HAS_FIELD(RaHost, host, touch) && host->set_screens(host, 2, screens) == RA_OK;
    cafe::Picture pictures[2];
    std::vector<uint8_t> turned[2];
    while (!game->over)
    {
        ReadPad(host);
        const uint32_t fresh = cafe::WaitForPictures(pictures, 4);
        RaFrame frames[2]{};
        RaScreenFrame shown[2]{};
        const RaScreenFrame* list[2];
        uint32_t count = 0;
        for (uint32_t s = 0; s < 2; s++)
        {
            const cafe::Picture& picture = pictures[s];
            if (!(fresh >> s & 1) || !picture.width || !picture.height) continue;
            turned[s].resize(picture.pixels.size());
            for (size_t i = 0; i < turned[s].size(); i += 4)       // red, green, blue -> blue, green, red
            {
                turned[s][i] = picture.pixels[i + 2];
                turned[s][i + 1] = picture.pixels[i + 1];
                turned[s][i + 2] = picture.pixels[i];
                turned[s][i + 3] = 0xFF;
            }
            RaFrame& frame = frames[s];
            frame.struct_size = sizeof frame;
            frame.kind = RA_FRAME_CPU_BGRA8;
            frame.width = picture.width;
            frame.height = picture.height;
            frame.aspect = 16.0f / 9.0f;
            frame.pixels = turned[s].data();
            frame.pitch = picture.width * 4;
            frame.done_us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            shown[s] = { sizeof(RaScreenFrame), s, 0, RA_SCREEN_NEW, &frame };
            list[count++] = &shown[s];
        }
        if (!count) continue;
        if (both) host->present_screens(host, count, list);
        else if (fresh & 1) host->present(host, &frames[0]);       // (a host that knows one screen: the television)
    }
    if (host->rumble) host->rumble(host, 0, 0, 0);
}

void Play(RaGame* game)
{
    {
        std::lock_guard lock(game->lock);
        if (game->stopping)          // (before it began: it doesn't)
        {
            game->over = true;
            game->changed.notify_all();
            return;
        }
        game->running = true;
    }
    Say(RA_LOG_INFO, game->setup.threads.sideBySide ? "the console's cores run at the same time" : "the console's cores run one after the other");
    const cafe::GameEnd end = cafe::RunGame(game->setup);
    if (end.how == cafe::GameEnd::Failed)
    {
        Say(RA_LOG_ERROR, end.text);
        game->host->notice(game->host, RA_NOTICE_WARNING, "The game stopped", end.text.c_str());
    }
    else if (end.how == cafe::GameEnd::Waits)
    {
        Say(RA_LOG_WARN, "every thread of the game waits for good");
        game->host->notice(game->host, RA_NOTICE_WARNING, "The game stopped",
                           "Nothing goes on in it any more: all its threads wait for something. That may be a fault of the game or of RecompArch.");
    }
    else Say(RA_LOG_INFO, end.forced ? "the game was ended: it did not leave by itself" : std::format("the game ended itself ({})", end.code));
    std::lock_guard lock(game->lock);
    game->over = true;
    game->changed.notify_all();
}

// ------------------------------------------------------------------ the table's functions
int Probe(const RaHost*, const RaGameInfo* info) { return info->console && !std::strcmp(info->console, "wiiu"); }

RaGame* Open(const RaHost* host, const RaGameInfo* info, char* error, size_t errorSize)
{
    const auto fail = [&](const char* why) -> RaGame* {
        if (error && errorSize) std::snprintf(error, errorSize, "%s", why);
        return nullptr;
    };
    if (s_game) return fail("a Wii U game is open already");
    const auto given = [](const char* path) { return PathFromUtf8(path ? path : ""); };
    const fs::path picked = info->disc_image && *info->disc_image ? given(info->disc_image) : given(info->install_dir) / "cafe_image.bin";
    const fs::path library = given(info->game_code_lib);
    std::error_code e;
    const bool prepared = picked.filename() == "cafe_image.bin";
    if (prepared && !fs::is_regular_file(picked, e)) return fail("cafe_image.bin is missing: build the game again");
    if (!prepared && !fs::exists(picked, e)) return fail("The game's file or folder isn't there any more.");
    if (!prepared && (library.empty() || !fs::is_regular_file(library, e))) return fail("The game's code hasn't been built yet. Build the game first.");
    char saves[4096];
    if (host->path(host, RA_PATH_SAVES, saves, sizeof saves) != RA_OK) return fail("there is no folder for its saves");
    auto game = std::make_unique<RaGame>();
    game->host = host;
    std::string why;
    cafe::GameImage image;
    if (!cafe::LoadCode(prepared ? picked.parent_path() / cafe::kCodeLibrary : library, game->setup.code, why, &image)) return fail(why.c_str());
    if (prepared)
    {
        game->setup.image = PathToUtf8(picked);
        game->setup.content = PathToUtf8(picked.parent_path() / "content");
    }
    else
    {
        if (!image.bytes) return fail("The game's code was built for another version of RecompArch. Build the game again.");
        game->setup.imageBytes = image.bytes;
        game->setup.imageSize = image.size;
        const cafe::ProgramFolder parts = cafe::FindParts(picked);
        game->setup.title = parts.title;
        game->setup.arguments = parts.arguments;
        game->setup.content = PathToUtf8(parts.content);
        Say(RA_LOG_INFO, std::format("the program {}{}, its files {}", PathToUtf8(picked.filename()), parts.name.empty() ? "" : " (" + parts.name + ")",
                                     parts.content.empty() ? std::string("none") : game->setup.content));
        for (const std::string& argument : parts.arguments) Say(RA_LOG_INFO, "started with " + argument);
    }
    game->setup.save = PathToUtf8(PathFromUtf8(saves) / "wiiu" / "save");
    game->setup.card = PathToUtf8(PathFromUtf8(saves) / "wiiu" / "sdcard");
    game->setup.memory = PathToUtf8(PathFromUtf8(saves) / "wiiu" / "mlc");
    char cache[4096];
    if (host->path(host, RA_PATH_CACHE, cache, sizeof cache) == RA_OK) game->setup.cache = PathToUtf8(PathFromUtf8(cache) / "wiiu" / "graphics");
    else game->setup.cache = PathToUtf8((prepared ? picked : library).parent_path() / "cache");
    // (RECOMP_WIIU_FONT, RECOMP_WIIU_MLC: tests)
    const char* const font = std::getenv("RECOMP_WIIU_FONT");
    const char* const storage = std::getenv("RECOMP_WIIU_MLC");
    game->setup.font = font ? font : PathToUtf8(ConsoleFiles() / "shared_font.ttf");
    game->setup.console = storage ? storage : PathToUtf8(ConsoleFiles() / "mlc");
    game->setup.tell = [host](const std::string& title, const std::string& text) { host->notice(host, RA_NOTICE_WARNING, title.c_str(), text.c_str()); };
    game->setup.saved = [game = game.get()] {
        std::lock_guard lock(game->lock);
        game->saved = true;
        game->changed.notify_all();
    };
    s_game = game.get();
    // (nothing recompiled is found then, so everything goes through the interpreter; the console's own functions stay ours)
    if (const std::string compiled = Setting("wiiu.compiled"); compiled == "0" || compiled == "false")
    {
        game->setup.code.functionCount = 0;
        Say(RA_LOG_INFO, "the compiled code is off: everything is interpreted");
    }
    // The sound goes to the host, which measures it and plays it (muted in tests). The host has one output: what the GamePad's
    // speakers would play is mixed into the television's (cafe_sound.h)
    s_mixer.Set(cafe::PadSoundFrom(Setting("wiiu.gamepad_sound")));
    cafe::SetSoundSink([host](int device, const int16_t* samples, uint32_t frames, uint32_t channels) {
        if (!host->audio_push) return;
        s_mixer.Take(device, samples, frames, channels, [host](int, const int16_t* mixed, uint32_t count, uint32_t sides) {
            const RaAudioBlock block{ sizeof(RaAudioBlock), RA_SAMPLES_S16, mixed, count, sides, 48000 };
            host->audio_push(host, &block);
        });
    });
#ifdef __ANDROID__
    const unsigned hostThreads = 1;     // a phone has eight, but some are slow ones: not measured, so not by itself
#else
    const unsigned hostThreads = std::thread::hardware_concurrency();
#endif
    game->setup.threads.sideBySide = cafe::CoresAtTheSameTime(Setting("wiiu.cores"), hostThreads);
    game->setup.threads = cafe::SettingsFromEnvironment(game->setup.threads);
    return game.release();
}

// Until the game's end. It has threads of its own; this one is the window's.
int Start(RaGame* game)
{
    std::thread play(Play, game), show(ShowPictures, game);
    while (!game->over)
    {
#ifdef _WIN32
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
        for (MSG message; PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);)
        {
            if (message.message == WM_QUIT) cafe::StopGame();
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
#else
        std::unique_lock lock(game->lock);
        game->changed.wait(lock, [&] { return game->over.load(); });
#endif
    }
    play.join();
    show.join();
    // (the program ends its process right after this: a Stop that is still at work has to be through)
    std::unique_lock lock(game->lock);
    game->changed.wait_for(lock, std::chrono::seconds(5), [&] { return !game->stops; });
    return RA_OK;
}
int Pause(RaGame* game, int paused)
{
    game->paused = paused != 0;
    cafe::unfinished::Paused(paused != 0);      // (a removed save isn't forgotten while the game stands still)
    if (!paused) cafe::ForgetPad();             // (what was pressed in the pause was for the program's menu)
    cafe::HoldThreads(paused != 0);
    return RA_OK;
}
// (the hub saved settings while the game plays: how the screens are shown is the host's, the GamePad's sound changes at once, the
// rest is for the next start)
int ApplySettings(RaGame*)
{
    s_mixer.Set(cafe::PadSoundFrom(Setting("wiiu.gamepad_sound")));
    return RA_OK;
}
RaRunState State(RaGame* game)
{
    if (game->over || game->stopping) return RA_STATE_STOPPING;
    if (!game->running) return RA_STATE_STARTING;
    return game->paused ? RA_STATE_PAUSED : RA_STATE_RUNNING;
}
// The game is asked to leave, as the HOME menu does it, so that it can save. If it doesn't, it is ended after
// kPatience, counted from its last change to a save; at the latest after kLongest. A save cut off by that goes back to the
// one before (cafe_unfinished.h).
// A game that gave up the screen has heard it and is on its way out: it gives back all it has, piece by piece, which takes some
// games two seconds and more. It gets kLongest. (kPatience is for one that hangs, or never asks what the console wants.)
// The answer says that the saves are settled: the host ends the program then. What is left after them only gives back the graphics
// and memory. It gets kLastThings (it also writes down the shaders it made); a graphics card that is busy may take far longer.
int StopNow(RaGame* game);
int Stop(RaGame* game)
{
    { std::lock_guard lock(game->lock); game->stops++; }
    const int result = StopNow(game);
#ifdef CAFE_CHECKS
    if (const char* slow = std::getenv("RECOMP_TEST_SLOW_STOP")) std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(slow)));
#endif
    std::lock_guard lock(game->lock);
    game->stops--;
    game->changed.notify_all();
    return result;
}
int StopNow(RaGame* game)
{
    using Clock = std::chrono::steady_clock;
    constexpr std::chrono::milliseconds kPatience{ 1500 }, kLongest{ 4000 }, kStep{ 20 },     // (cafe_unfinished.cpp needs some of 2 s too)
        kLastThings{ 1000 }, kAll{ 5500 };        // (all of it within what the host allows: family_core.h kFamilyStopLimitMs)
    {
        std::lock_guard lock(game->lock);
        game->stopping = true;
        if (!game->running || game->over) return RA_OK;
    }
    if (std::getenv("RECOMP_WIIU_DEBUG")) cafe::SayThreads([](const char* line) { Say(RA_LOG_INFO, line); });
    cafe::unfinished::Stopping();
    cafe::unfinished::Paused(false);
    cafe::HoldThreads(false);
    cafe::AskToLeave();
    const Clock::time_point asked = cafe::unfinished::Now();        // (in the game's time, as its last change)
    std::unique_lock lock(game->lock);
    const auto over = [&] { return game->over.load(); };
    const auto saved = [&] { return game->saved || game->over; };
    const Clock::time_point end = Clock::now() + kAll;
    const auto lastThings = [&] { game->changed.wait_until(lock, std::min(end, Clock::now() + kLastThings), over); return RA_OK; };
    const auto limit = [&] {
        if (cafe::GaveUpScreen()) return asked + kLongest;
        return std::min(asked + kLongest, std::max(asked, cafe::unfinished::LastChange()) + kPatience);
    };
    while (cafe::unfinished::Now() < limit())
        if (game->changed.wait_for(lock, kStep, saved)) return lastThings();
    lock.unlock();
    if (std::getenv("RECOMP_WIIU_DEBUG")) cafe::SayThreads([](const char* line) { Say(RA_LOG_INFO, line); });
    cafe::StopGame();
    lock.lock();
    return game->changed.wait_for(lock, kPatience, saved) ? lastThings() : RA_ERR_FAILED;
}
}

// The host is about to write a crash report: what the game was doing
static void OnCrash(RaGame*)
{
    cafe::SayWhereGuestIs([](const char* line) { if (s_game) s_game->host->log(s_game->host, RA_LOG_ERROR, "wiiu", line); });
}

// what the shared code needs of a program
void Log_Write(int level, const std::string& text)
{
    static const bool all = std::getenv("RECOMP_WIIU_DEBUG") != nullptr;       // (the finest lines too: refused files and the like)
    if (all && level == 0) level = 1;
    Say(level > 2 ? RA_LOG_ERROR : level > 1 ? RA_LOG_WARN : level > 0 ? RA_LOG_INFO : RA_LOG_DEBUG, text);
}
[[noreturn]] void Fatal(const std::string& text)
{
    Say(RA_LOG_ERROR, text);
    std::abort();                    // (the host's crash handler writes the report)
}

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t abi)
{
    static const RaFamily family = [] {
        RaFamily f{};
        f.struct_size = sizeof f;
        f.abi = RA_FAMILY_ABI;
        f.id = "wiiu";
        f.name = "Wii U";
        f.settings = kRaCafeSettings;
        f.setting_count = (uint32_t)RA_CAFE_SETTING_COUNT;
        f.probe = Probe;
        f.open = Open;
        f.start = Start;
        f.pause = Pause;
        f.state = State;
        f.apply_settings = ApplySettings;
        f.stop = Stop;
        f.on_crash = OnCrash;
        return f;
    }();
    return abi == RA_FAMILY_ABI ? &family : nullptr;
}
