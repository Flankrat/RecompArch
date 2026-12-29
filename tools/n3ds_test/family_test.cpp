// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_n3ds_family_test: the Nintendo 3DS family's library (runtime/n3ds/n3ds_family.cpp) in a made-up hub, with a
// program of our own (family_program.c). No window, no sound, no graphics card needed.
//   decoder    a program that asks for the New 3DS's video decoder gets an answer (it waited for ever: a black screen)
//   save       Stop in the middle of a save: the program finishes it first
//   hand       where the finger is on the lower screen, and which button is which
//   busy       a program that keeps the console's own software busy for ever: Stop ends it all the same
//   again      Pause holds the console, letting go makes it go on
// Every case is a process of its own, as in the hub: a console starts once.
//
// usage: recomparch_n3ds_family_test [CASE FOLDER]      Exit code 0: everything passed.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

#include "family/family.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace
{
const uint32_t kProgram[] = {
#include "family_program.inc"
};
fs::path s_folder;
std::atomic<int> s_pictures{ 0 };
std::mutex s_lock;
RaPad s_pad{};
RaPointer s_pointer{};
std::string s_notices;
int s_failures = 0;

void Check(bool ok, const std::string& what)
{
    if (!ok) s_failures++, std::printf("FAIL: %s\n", what.c_str()), std::fflush(stdout);
}
std::string Utf8(const fs::path& p)
{
    const std::u8string text = p.u8string();
    return { text.begin(), text.end() };
}

// ------------------------------------------------------------------ the hub
int Path(const RaHost*, RaPathKind kind, char* out, size_t size)
{
    const fs::path p = s_folder / (kind == RA_PATH_SAVES ? "saves" : kind == RA_PATH_LOGS ? "logs" : "other");
    fs::create_directories(p);
    std::snprintf(out, size, "%s", Utf8(p).c_str());
    return RA_OK;
}
const char* Setting(const RaHost*, const char*) { return nullptr; }
int Present(const RaHost*, const RaFrame* f)
{
    if (f->kind == RA_FRAME_CPU_BGRA8 && f->width && f->height) s_pictures++;
    return RA_OK;
}
int Sound(const RaHost*, const RaAudioBlock*) { return RA_OK; }
int Pad(const RaHost*, uint32_t port, RaPad* out)
{
    std::lock_guard lock(s_lock);
    const uint32_t size = out->struct_size;
    *out = s_pad;
    out->struct_size = size;
    out->connected = port == 0;
    return RA_OK;
}
int Pointer(const RaHost*, uint32_t, RaPointer* out)
{
    std::lock_guard lock(s_lock);
    const uint32_t size = out->struct_size;
    *out = s_pointer;
    out->struct_size = size;
    return RA_OK;
}
void Log(const RaHost*, RaLogLevel, const char*, const char* text) { std::printf("  %s\n", text), std::fflush(stdout); }
void Note(const RaHost*, const char*, const char*) {}
void Notice(const RaHost*, RaNoticeKind, const char* title, const char* text)
{
    std::lock_guard lock(s_lock);
    s_notices += std::string(title) + ": " + text + "\n";
}

// ------------------------------------------------------------------ the program
// A .3dsx with one part: the code at 0x100000. `what`: the word behind the first instruction
void WriteProgram(const fs::path& file, uint32_t what)
{
    std::vector<uint32_t> code(std::begin(kProgram), std::end(kProgram));
    code[1] = what;
    const uint32_t head[] = { 0x58534433 /* 3DSX */, 8u << 16 | 0x20, 0, 0, (uint32_t)(code.size() * 4), 4, 4, 0 }, tables[6] = {}, rest[2] = {};
    std::ofstream out(file, std::ios::binary);
    for (const auto& [data, size] : { std::pair<const void*, size_t>{ head, sizeof head }, { tables, sizeof tables }, { code.data(), code.size() * 4 }, { rest, sizeof rest } })
        out.write((const char*)data, (std::streamsize)size);
}

// What the program has said so far
std::string Said()
{
    std::ifstream in(s_folder / "logs" / "n3ds_console.txt", std::ios::binary);
    return { std::istreambuf_iterator<char>(in), {} };
}
bool Says(const std::string& text) { return Said().find(text) != std::string::npos; }
// (a busy PC may take its time: what must never happen is a wait for ever)
bool Wait(const std::function<bool()>& until, int seconds = 60)
{
    for (const auto end = Clock::now() + std::chrono::seconds(seconds); Clock::now() < end; std::this_thread::sleep_for(std::chrono::milliseconds(10)))
        if (until()) return true;
    return false;
}

struct Case
{
    const char* name;
    uint32_t what;
    std::function<void(const RaFamily*, RaGame*, const std::atomic<bool>& over)> play;      // on a thread of its own, from the console's start on
    std::function<void()> after;
};
const Case kCases[] = {
    { "decoder", 0,
      [](const RaFamily* family, RaGame* game, const std::atomic<bool>& over)
      {
          const bool ended = Wait([&] { return over.load(); });
          Check(ended, "a program that asks for the video decoder waits for ever");
          if (!ended) family->stop(game);
      },
      []
      {
          Check(Says("there 00000000"), "the video decoder's service isn't there");
          Check(Says("decoder 00000000 d8c173f4"), "the video decoder doesn't refuse: " + Said().substr(Said().find("decoder ") == std::string::npos ? 0 : Said().find("decoder "), 40));
          Check(Says("again 00080040"), "the answer has another form");
          Check(s_notices.find("video decoder") != std::string::npos, "the player isn't told: " + s_notices);
          Check(s_notices.find("video decoder") == s_notices.rfind("The program asked for the video decoder") + std::strlen("The program asked for the "), "the player is told more than once: " + s_notices);
      } },
    { "save", 1,
      [](const RaFamily* family, RaGame* game, const std::atomic<bool>&)
      {
          Check(Wait([] { return Says("begun 00000003"); }), "the program doesn't save");
          Check(family->stop(game) == RA_OK, "Stop isn't through");
      },
      []
      {
          std::ifstream in(s_folder / "saves" / "3ds" / "sdmc" / "save.bin", std::ios::binary);
          std::vector<uint32_t> words(4097);
          in.read((char*)words.data(), 4 * 4097);
          Check(in.gcount() == 16384, "the save has " + std::to_string(in.gcount()) + " bytes instead of 16384");
          words.resize((size_t)std::max<std::streamsize>(in.gcount(), 4) / 4);
          Check(std::all_of(words.begin(), words.end(), [&](uint32_t w) { return w == words[0]; }), "the save is half old and half new");
          Check(words[0] == 3, "Stop didn't wait for the save that was begun: number " + std::to_string(words[0]) + " is there instead of 3");
      } },
    { "hand", 2,
      [](const RaFamily* family, RaGame* game, const std::atomic<bool>&)
      {
          Check(Wait([] { return Says("finger fffffffe"); }), "the program sees no lower screen");
          const auto point = [](float x, float y, uint32_t buttons, uint16_t held)
          {
              std::lock_guard lock(s_lock);
              s_pointer.valid = 1, s_pointer.x = x, s_pointer.y = y, s_pointer.buttons = buttons;
              s_pad.buttons = held;
          };
          // dot 80 across and 60 down of the lower screen: dot 120, 300 of the whole picture's 400 x 480
          point(-0.4f, -0.25f, 1, 0x2000);
          Check(Wait([] { return Says("finger 003c0050") || Says("finger 003c004f") || Says("finger 003b0050") || Says("finger 003b004f"); }, 20), "the finger isn't where it was put");
          Check(Wait([] { return Says("buttons 00000001"); }, 20), "the pad's right button isn't the 3DS's A");
          point(-0.4f, -0.25f, 0, 0);
          const auto lifted = [] { const std::string said = Said(); return said.rfind("finger fffffffe") > said.rfind("finger 003"); };
          Check(Wait(lifted, 20), "the finger isn't lifted");
          const size_t before = Said().rfind("finger");
          point(-0.4f, 0.25f, 1, 0x4000);              // (the upper screen: nothing to touch)
          Check(Wait([] { return Says("buttons 00000800"); }, 20), "the pad's left button isn't the 3DS's Y");
          Check(Said().rfind("finger") == before, "the upper screen can be touched");
          Check(family->stop(game) == RA_OK, "Stop isn't through");
      },
      [] {} },
    { "busy", 3,
      [](const RaFamily* family, RaGame* game, const std::atomic<bool>&)
      {
          Check(Wait([] { return Says("busy 00000000"); }), "the program doesn't start");
          std::this_thread::sleep_for(std::chrono::milliseconds(200));
          Check(family->stop(game) == RA_OK, "Stop isn't through");
      },
      [] {} },
    { "again", 2,
      [](const RaFamily* family, RaGame* game, const std::atomic<bool>&)
      {
          Check(Wait([] { return s_pictures > 5; }), "no pictures");
          family->pause(game, 1);
          std::this_thread::sleep_for(std::chrono::milliseconds(300));
          const int before = s_pictures;
          std::this_thread::sleep_for(std::chrono::milliseconds(500));
          Check(s_pictures == before && family->state(game) == RA_STATE_PAUSED, "Pause doesn't hold the console");
          family->pause(game, 0);
          Check(Wait([&] { return s_pictures > before + 5; }), "the console doesn't go on after a pause");
          family->pause(game, 1);
          Check(family->stop(game) == RA_OK, "Stop isn't through in a pause");
      },
      [] {} },
};

// ------------------------------------------------------------------ one case
int Play(const Case& c, const fs::path& self)
{
#ifdef _WIN32
    const HMODULE library = LoadLibraryW((self.parent_path() / "recomparch_n3ds.dll").c_str());
    const auto get = library ? (RaFamilyGetFn)(void*)GetProcAddress(library, RA_FAMILY_GET_NAME) : nullptr;
#else
    void* const library = dlopen((self.parent_path() / "librecomparch_n3ds.so").c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!library) std::puts(dlerror());
    const auto get = library ? (RaFamilyGetFn)dlsym(library, RA_FAMILY_GET_NAME) : nullptr;
#endif
    const RaFamily* family = get ? get(RA_FAMILY_ABI) : nullptr;
    if (!family) return std::puts("FAIL: the 3DS's library beside this program can't be loaded"), 1;
    RaHost host{};
    host.struct_size = sizeof host, host.abi = RA_FAMILY_ABI;
    host.path = Path, host.setting = Setting, host.present = Present, host.audio_push = Sound, host.pad = Pad, host.pointer = Pointer;
    host.log = Log, host.crash_note = Note, host.notice = Notice;
    const fs::path file = s_folder / "program.3dsx";
    WriteProgram(file, c.what);
    const std::string name = Utf8(file);
    RaGameInfo info{};
    info.struct_size = sizeof info;
    info.game_id = info.core = info.install_dir = info.game_code_lib = "";
    info.console = "n3ds", info.disc_image = name.c_str();
    char error[512] = "";
    RaGame* const game = family->open(&host, &info, error, sizeof error);
    if (!game) return std::printf("FAIL: not opened: %s\n", error), 1;
    std::atomic<bool> over{ false };
    std::thread player([&] { c.play(family, game, over); });
    std::thread([] { std::this_thread::sleep_for(std::chrono::minutes(4)); std::puts("FAIL: it doesn't come to an end"); std::fflush(stdout); std::_Exit(1); }).detach();
    Check(family->start(game) == RA_OK, "the console doesn't start");
    over = true;
    player.join();
    c.after();
    std::fflush(stdout);
    return s_failures ? 1 : 0;      // (an ordinary end, with everything taken down: a crash in that counts as well)
}
}   // namespace

int main(int argc, char** argv)
{
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    wchar_t name[32768];
    GetModuleFileNameW(nullptr, name, 32768);
    const fs::path self(name);
#else
    const fs::path self = fs::read_symlink("/proc/self/exe");
#endif
    if (argc == 3)
    {
        s_folder = fs::path(argv[2]);
        for (const Case& c : kCases)
            if (!std::strcmp(c.name, argv[1])) return Play(c, self);
        return std::printf("no case is called %s\n", argv[1]), 1;
    }
    if (argc != 1) return std::puts("usage: recomparch_n3ds_family_test [CASE FOLDER]"), 1;
#ifdef _WIN32
    const unsigned long number = GetCurrentProcessId();
    _putenv_s("RECOMP_N3DS_RENDERER", "processor");      // (GitHub's computers have no graphics card, and it is the same with one)
#else
    const unsigned long number = (unsigned long)getpid();
    setenv("RECOMP_N3DS_RENDERER", "processor", 1);
#endif
    const fs::path base = fs::temp_directory_path() / ("recomparch-n3ds-family-" + std::to_string(number));
    int failed = 0;
    for (const Case& c : kCases)
    {
        const fs::path folder = base / c.name;
        fs::create_directories(folder);
        std::string command = "\"" + self.string() + "\" " + c.name + " \"" + folder.string() + "\"";
#ifdef _WIN32
        command = "\"" + command + "\"";                // (cmd takes the outer ones away)
#endif
        std::printf("%s\n", c.name), std::fflush(stdout);
        const bool ok = std::system(command.c_str()) == 0;
        std::printf("%s: %s\n", c.name, ok ? "ok" : "FAILED"), std::fflush(stdout);
        failed += !ok;
    }
    std::error_code e;
    fs::remove_all(base, e);
    std::printf("recomparch_n3ds_family_test: %d cases, %d failed\n", (int)std::size(kCases), failed);
    return failed ? 1 : 0;
}
