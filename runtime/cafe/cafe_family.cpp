// SPDX-License-Identifier: GPL-3.0-or-later
// The Wii U as a console family (../family/family.h): a library beside the program, which shows the
// pictures it makes and gives it the player's pad and settings. A game is a folder, made by
// tools/build_cafe_game.py:
//   cafe_image.bin        the game's memory at its start
//   cafe_code.dll / .so   its recompiled functions
//   content               its files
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
#endif

#include "../family/family.h"
#include "../platform/utf8_path.h"
#include "cafe_library.h"
#include "cafe_life.h"
#include "cafe_loader.h"
#include "cafe_pad.h"
#include "cafe_screen.h"
#include "cafe_sound.h"
#include "cafe_unfinished.h"

namespace fs = std::filesystem;

struct RaGame
{
    const RaHost* host = nullptr;
    cafe::GameSetup setup;
    std::atomic<bool> paused{ false }, over{ false }, stopping{ false };
    std::atomic<bool> running{ false };
    std::mutex lock;
    std::condition_variable changed;
};

namespace
{
RaGame* s_game = nullptr;            // one per process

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
    cafe::SetPad(state);
}

// The host shows one picture for now: the one the setting names (several at once: family.h revision 6).
void ShowPictures(RaGame* game)
{
    const RaHost* host = game->host;
    const cafe::Screen screen = Setting("wiiu.screen") == "gamepad" ? cafe::Screen::GamePad : cafe::Screen::Television;
    cafe::Picture picture;
    std::vector<uint8_t> turned;
    while (!game->over)
    {
        ReadPad(host);
        if (!cafe::WaitForPicture(screen, picture, 4)) continue;
        turned.resize(picture.pixels.size());
        for (size_t i = 0; i < turned.size(); i += 4)       // red, green, blue -> blue, green, red
        {
            turned[i] = picture.pixels[i + 2];
            turned[i + 1] = picture.pixels[i + 1];
            turned[i + 2] = picture.pixels[i];
            turned[i + 3] = 0xFF;
        }
        RaFrame frame{};
        frame.struct_size = sizeof frame;
        frame.kind = RA_FRAME_CPU_BGRA8;
        frame.width = picture.width;
        frame.height = picture.height;
        frame.aspect = 16.0f / 9.0f;
        frame.pixels = turned.data();
        frame.pitch = picture.width * 4;
        frame.done_us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        host->present(host, &frame);
    }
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
    const fs::path image = info->disc_image && *info->disc_image ? PathFromUtf8(info->disc_image)
                                                                 : PathFromUtf8(info->install_dir ? info->install_dir : "") / "cafe_image.bin";
    std::error_code e;
    if (!fs::is_regular_file(image, e)) return fail("cafe_image.bin is missing: build the game again");
    char saves[4096];
    if (host->path(host, RA_PATH_SAVES, saves, sizeof saves) != RA_OK) return fail("there is no folder for its saves");
    auto game = std::make_unique<RaGame>();
    game->host = host;
    game->setup.image = PathToUtf8(image);
    std::string why;
    if (!cafe::LoadCode(image.parent_path() / cafe::kCodeLibrary, game->setup.code, why)) return fail(why.c_str());
    game->setup.content = PathToUtf8(image.parent_path() / "content");
    game->setup.save = PathToUtf8(PathFromUtf8(saves) / "wiiu" / "save");
    game->setup.card = PathToUtf8(PathFromUtf8(saves) / "wiiu" / "sdcard");
    char cache[4096];
    if (host->path(host, RA_PATH_CACHE, cache, sizeof cache) == RA_OK) game->setup.cache = PathToUtf8(PathFromUtf8(cache) / "wiiu" / "graphics");
    else game->setup.cache = PathToUtf8(image.parent_path() / "cache");
    game->setup.tell = [host](const std::string& title, const std::string& text) { host->notice(host, RA_NOTICE_WARNING, title.c_str(), text.c_str()); };
    s_game = game.get();
    // The television's sound goes to the host, which measures it and plays it (muted in tests). The GamePad's
    // speaker is left out until the host has a second output (family.h; it comes with several screens).
    cafe::SetSoundSink([host](int device, const int16_t* samples, uint32_t frames, uint32_t channels) {
        if (device != cafe::kTelevision || !host->audio_push) return;
        const RaAudioBlock block{ sizeof(RaAudioBlock), RA_SAMPLES_S16, samples, frames, channels, 48000 };
        host->audio_push(host, &block);
    });
    game->setup.threads.sideBySide = Setting("wiiu.cores") == "side";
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
RaRunState State(RaGame* game)
{
    if (game->over || game->stopping) return RA_STATE_STOPPING;
    if (!game->running) return RA_STATE_STARTING;
    return game->paused ? RA_STATE_PAUSED : RA_STATE_RUNNING;
}
// The game is asked to leave, as the HOME menu does it, so that it can save. If it doesn't, it is ended after
// kPatience, counted from its last change to a save; at the latest after kLongest, because the host ends the
// process 5 seconds after its own request. A save cut off by that goes back to the one before (cafe_unfinished.h).
int Stop(RaGame* game)
{
    using Clock = std::chrono::steady_clock;
    constexpr std::chrono::milliseconds kPatience{ 2000 }, kLongest{ 4000 }, kStep{ 20 };
    const Clock::time_point asked = Clock::now();
    {
        std::lock_guard lock(game->lock);
        game->stopping = true;
        if (!game->running || game->over) return RA_OK;
    }
    cafe::unfinished::Paused(false);
    cafe::HoldThreads(false);
    cafe::AskToLeave();
    std::unique_lock lock(game->lock);
    const auto over = [&] { return game->over.load(); };
    while (Clock::now() < std::min(asked + kLongest, std::max(asked, cafe::unfinished::LastChange()) + kPatience))
        if (game->changed.wait_for(lock, kStep, over)) return RA_OK;
    lock.unlock();
    cafe::StopGame();
    lock.lock();
    return game->changed.wait_for(lock, kPatience, over) ? RA_OK : RA_ERR_FAILED;
}

const RaSetting kSettings[] = {
    { "screen", "Picture", "Which of the console's two pictures is shown.", "graphics", RA_SETTING_CHOICE, "tv", "tv=Television|gamepad=GamePad", 0, 0, 0 },
    { "cores", "Processor cores", "How the console's three cores run. One after the other is the safe choice and always goes the same way; at the same time is "
      "faster on a PC with several free cores.", "system", RA_SETTING_CHOICE, "turns", "turns=One after the other|side=At the same time", 0, 0, 0 },
};
}

// what the shared code needs of a program
void Log_Write(int level, const std::string& text)
{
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
        f.settings = kSettings;
        f.setting_count = (uint32_t)std::size(kSettings);
        f.probe = Probe;
        f.open = Open;
        f.start = Start;
        f.pause = Pause;
        f.state = State;
        f.stop = Stop;
        return f;
    }();
    return abi == RA_FAMILY_ABI ? &family : nullptr;
}
