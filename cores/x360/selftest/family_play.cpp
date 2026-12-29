// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// recomparch_x360_play: plays RecompArch's own Xbox 360 test program (tools/x360_test) from its console family
// library, the way the hub does, with a host that is only this file: no window, no graphics card (ReXGlue's null
// driver), two controllers that are plugged, unplugged and pressed here. It waits for what the program says in its log
// ("owntest: ...") before each next step, so a slow computer only takes longer.
//
//   recomparch_x360_play <family library> <folder with default.xex> <empty folder for saves and logs> [story]
//
// The stories (which port is which player: host/pad_players.h has the rule):
//   two       controllers 1 and 2 from the start, each unplugged and back, a save, the tone (without a name: this one)
//   second    only controller 2; then one comes to port 1, while controller 2's motors run
//   gap       only controllers 2 and 3; then one comes to port 1
//   moved     controller 1 goes on at port 2
//   keyboard  port 1 always has a controller (mapped to the keyboard), and the first to press is controller 2
//   away      controller 1 is away longer than a moment
//
// Exit code 0 when every step came, the tone had its level, and the game ended by itself with Start.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "family.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {
// Where this host writes: its own copy of the standard output, made before the library is loaded. On Windows the
// library leads the standard output into its log, so a line printed there would never be seen, and would come back
// through Log as if the program had said it again.
FILE* g_out = stdout;
fs::path g_folder;
std::mutex g_lock;
std::vector<std::string> g_said;   // the program's lines that no step has looked at yet
RaPad g_pads[4];
std::atomic<int> g_motors[4];   // how strong each port's motors run
std::atomic<float> g_peak{0.0f};

int Path(const RaHost*, RaPathKind kind, char* out, size_t size) {
  const char* const names[] = {"", ".", "saves", "cache", "logs", "screenshots"};
  if (kind < RA_PATH_GAME || kind > RA_PATH_SCREENSHOTS) return RA_ERR_FAILED;
  const fs::path p = (g_folder / names[kind]).lexically_normal();
  std::error_code ec;
  fs::create_directories(p, ec);
  const std::u8string text = p.u8string();
  if (ec || text.size() >= size) return RA_ERR_FAILED;
  std::memcpy(out, text.c_str(), text.size() + 1);
  return RA_OK;
}

const char* Setting(const RaHost*, const char*) { return nullptr; }   // (each row's default)
int Present(const RaHost*, const RaFrame*) { return RA_OK; }
int FrameTarget(const RaHost*, RaFrameTarget* out) {
  out->width = 1280, out->height = 720, out->focused = 1, out->refresh_mhz = 60000;
  return RA_OK;
}

int AudioPush(const RaHost*, const RaAudioBlock* b) {
  if (b->format != RA_SAMPLES_F32) return RA_ERR_FAILED;
  float peak = g_peak;
  for (size_t i = 0; i < size_t(b->frames) * b->channels; i++) peak = std::max(peak, std::fabs(static_cast<const float*>(b->samples)[i]));
  g_peak = peak;
  return RA_OK;
}

int Pad(const RaHost*, uint32_t port, RaPad* out) {
  if (port >= 4) return RA_ERR_FAILED;
  std::lock_guard lock(g_lock);
  const uint32_t size = out->struct_size;
  *out = g_pads[port];
  out->struct_size = size;
  return RA_OK;
}

int Rumble(const RaHost*, uint32_t port, uint16_t low, uint16_t high) {
  if (port >= 4) return RA_ERR_FAILED;
  g_motors[port] = low + high;
  return RA_OK;
}
int Pointer(const RaHost*, uint32_t, RaPointer*) { return RA_ERR_FAILED; }
int Body(const RaHost*, RaBodyFrame*) { return RA_ERR_FAILED; }
float Action(const RaHost*, const char*) { return 0.0f; }

void Log(const RaHost*, RaLogLevel level, const char*, const char* text) {
  const char* own = std::strstr(text, "owntest: ");
  if (!own && level < RA_LOG_WARN) return;
  std::fprintf(g_out, "%s\n", text);
  std::fflush(g_out);
  if (!own) return;
  std::lock_guard lock(g_lock);
  g_said.push_back(own + std::strlen("owntest: "));
}

void CrashNote(const RaHost*, const char*, const char*) {}
void Notice(const RaHost*, RaNoticeKind, const char* title, const char* text) { std::fprintf(g_out, "notice: %s: %s\n", title, text); }

void SetPad(int port, bool connected, unsigned buttons = 0) {
  std::lock_guard lock(g_lock);
  g_pads[port].connected = connected;
  g_pads[port].buttons = static_cast<uint16_t>(buttons);
}

[[noreturn]] void End(int code, const std::string& why) {
  std::fprintf(g_out, "%s: %s\n", code ? "FAILED" : "ok", why.c_str());
  std::fflush(g_out);
#ifdef _WIN32
  TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));   // (the game's threads may still run: as the hub ends one)
  std::abort();
#else
  _exit(code);
#endif
}

// Waits for a line of the program that begins and ends like this
void Expect(const char* step, const std::string& begin, const std::string& end = "", int seconds = 90) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  while (std::chrono::steady_clock::now() < until) {
    {
      std::lock_guard lock(g_lock);
      for (size_t i = 0; i < g_said.size(); i++) {
        std::string line = g_said[i];
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.starts_with(begin) && line.ends_with(end)) {
          g_said.erase(g_said.begin(), g_said.begin() + static_cast<ptrdiff_t>(i) + 1);
          return;
        }
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  End(1, std::string(step) + ": the program never said \"" + begin + " ..." + end + "\"");
}

// Presses a button of a port's controller (port 1: X, port 2: B, port 3: Y) and waits until the program hears it from this pad:
// 8 seconds, less than pad_players.h's moment, after which a held button makes any controller player 1
void Hear(const char* step, int port, int player) {
  const char* const names[] = {"4000", "2000", "8000"};
  SetPad(port, true, static_cast<unsigned>(std::stoul(names[port], nullptr, 16)));
  Expect(step, "pad " + std::to_string(player) + " presses " + names[port], "", 8);
  SetPad(port, true);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
}

void Rest() { std::this_thread::sleep_for(std::chrono::milliseconds(500)); }

std::string g_story = "two";
std::atomic<bool> g_ending{false};

void Finish(int port) {
  g_ending = true;
  SetPad(port, true, 0x10);
  Expect("Start", "ends after");
  std::this_thread::sleep_for(std::chrono::seconds(60));
  End(1, "the game said it ends, but its library never came back");
}

void Second() {
  Hear("controller 2 alone is player 1", 1, 1);
  SetPad(1, false);
  Rest();
  SetPad(1, true);
  Rest();
  Hear("it was unplugged and is player 1 again", 1, 1);
  SetPad(1, true, 0x100);   // (LB: the program turns this controller's motors on, and never off)
  Expect("LB", "pad 1 presses 0100", "", 8);
  SetPad(1, true);
  Rest();
  if (!g_motors[1] || g_motors[0]) End(1, "the motors of controller 2 don't run");
  SetPad(0, true);
  Rest();
  Hear("controller 1 is there but wasn't used", 1, 1);
  Hear("controller 1 is used", 0, 1);
  if (g_motors[1]) End(1, "controller 2 isn't player 1 any more, but its motors go on");
  Hear("now controller 2 is player 2", 1, 2);
  Finish(0);
}

void Gap() {
  Expect("two controllers", "pad 2 is there");
  Hear("controller 3 is player 2", 2, 2);
  Hear("controller 2 is player 1", 1, 1);
  SetPad(0, true);
  Rest();
  Hear("controller 1 is there but wasn't used", 1, 1);
  Hear("controller 1 is used", 0, 1);
  Hear("controller 3 keeps its place", 2, 2);
  Hear("controller 2 gets the next free one", 1, 3);
  Finish(0);
}

void Moved() {
  Hear("controller 1", 0, 1);
  SetPad(0, false);
  Rest();
  SetPad(1, true);
  Rest();
  Hear("it moved to port 2", 1, 1);
  SetPad(1, false);
  Rest();
  SetPad(0, true);
  Rest();
  Hear("and back to port 1", 0, 1);
  Finish(0);
}

void Keyboard() {
  Expect("two controllers", "pad 2 is there");
  Hear("controller 2 beside the keyboard", 1, 2);
  Hear("the keyboard", 0, 1);
  Hear("controller 2 again", 1, 2);
  Finish(1);
}

void Away() {
  Expect("two controllers", "pad 2 is there");
  Hear("controller 1", 0, 1);
  SetPad(0, false);
  Rest();
  Hear("controller 1 is away for a moment", 1, 2);
  std::this_thread::sleep_for(std::chrono::seconds(16));
  Hear("controller 1 is away for long", 1, 1);
  SetPad(0, true);
  Rest();
  Hear("controller 1 is back", 0, 1);
  Hear("controller 2 is player 2 again", 1, 2);
  Finish(0);
}

// The steps, beside the game (which runs on the main thread, as in the hub)
void Play() {
  Expect("the start", "no save");
  if (g_story == "second") Second();
  if (g_story == "gap") Gap();
  if (g_story == "moved") Moved();
  if (g_story == "keyboard") Keyboard();
  if (g_story == "away") Away();
  Expect("two controllers", "pad 2 is there");
  Hear("controller 1", 0, 1);
  Hear("controller 2", 1, 2);
  SetPad(0, false);
  Rest();
  Hear("controller 1 unplugged: controller 2 is still player 2", 1, 2);
  SetPad(0, true);
  Rest();
  Hear("controller 1 back", 0, 1);
  SetPad(1, false);
  Expect("controller 2 unplugged", "pad 2 is gone");
  // Controller 2 comes back while controller 1 is away: it is still player 2, not the first free place
  SetPad(0, false);
  Rest();
  SetPad(1, true);
  Expect("controller 2 back, controller 1 away", "pad 2 is there");
  SetPad(0, true);
  Rest();
  SetPad(1, true, 0x1000);
  Expect("A on controller 2", "save 1 is", "whole");
  SetPad(1, true);
  Rest();
  std::error_code ec;
  uintmax_t bytes = 0;
  for (const auto& e : fs::recursive_directory_iterator(g_folder / "saves", ec))
    if (e.path().filename() == "data.bin") bytes = e.file_size(ec);
  if (bytes != 0x10000) End(1, "the save isn't in the host's saves folder");
  const float peak = g_peak;
  if (peak < 0.24f || peak > 0.26f) End(1, "the tone's level is " + std::to_string(peak) + ", not 0.25");
  Finish(0);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc == 5) g_story = argv[4];
  if (argc < 4 || argc > 5 || (g_story != "two" && g_story != "second" && g_story != "gap" && g_story != "moved" && g_story != "keyboard" && g_story != "away")) {
    std::printf("recomparch_x360_play <family library> <folder with default.xex> <empty folder for saves and logs> [two|second|gap|moved|keyboard|away]\n");
    return 2;
  }
  const fs::path library = fs::absolute(argv[1]);
  const std::string install = fs::absolute(argv[2]).string(), code = library.string();
  g_folder = fs::absolute(argv[3]);
#ifdef _WIN32
  FILE* const own = _fdopen(_dup(_fileno(stdout)), "w");
#else
  FILE* const own = fdopen(dup(fileno(stdout)), "w");
#endif
  if (!own) End(2, "no copy of the standard output");
  g_out = own;
#ifdef _WIN32
  _putenv_s("RECOMP_X360_ARGS", "--gpu.driver=null");
  // (ReXGlue's DLLs lie one folder above the library: as family_host.cpp loads it)
  SetDllDirectoryW(library.parent_path().parent_path().c_str());
  HMODULE module = LoadLibraryExW(library.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!module) End(2, "the library doesn't load (error " + std::to_string(GetLastError()) + ")");
  const auto get = reinterpret_cast<RaFamilyGetFn>(reinterpret_cast<void*>(GetProcAddress(module, RA_FAMILY_GET_NAME)));
#else
  setenv("RECOMP_X360_ARGS", "--gpu.driver=null", 1);
  void* module = dlopen(library.c_str(), RTLD_NOW | RTLD_GLOBAL);
  if (!module) End(2, std::string("the library doesn't load: ") + dlerror());
  const auto get = reinterpret_cast<RaFamilyGetFn>(dlsym(module, RA_FAMILY_GET_NAME));
#endif
  const RaFamily* family = get ? get(RA_FAMILY_ABI) : nullptr;
  if (!family) End(2, "the library has no family for this host");
  for (RaPad& p : g_pads) p.struct_size = sizeof(p);
  SetPad(0, g_story != "second" && g_story != "gap");
  SetPad(1, g_story != "moved");
  SetPad(2, g_story == "gap");
  RaHost host{};
  host.struct_size = sizeof(host);
  host.abi = RA_FAMILY_ABI;
  host.path = Path, host.setting = Setting, host.present = Present, host.frame_target = FrameTarget, host.audio_push = AudioPush;
  host.pad = Pad, host.rumble = Rumble, host.pointer = Pointer, host.body = Body, host.action = Action;
  host.log = Log, host.crash_note = CrashNote, host.notice = Notice;
  RaGameInfo game{};
  game.struct_size = sizeof(game);
  game.game_id = "OWNTEST_X360", game.console = "x360", game.core = "core_x360";
  game.install_dir = install.c_str(), game.disc_image = "", game.game_code_lib = code.c_str();
  if (!family->probe(&host, &game)) End(1, "the library doesn't take the game");
  char why[256] = "";
  RaGame* running = family->open(&host, &game, why, sizeof(why));
  if (!running) End(1, why);
  std::thread(Play).detach();
  const int result = family->start(running);   // (until the game ends)
  const bool ended = g_ending;
  if (result != RA_OK || !ended) End(1, "the game ended with " + std::to_string(result) + (ended ? "" : " before its time"));
  End(0, g_story == "two" ? "two controllers, a save, the tone and the end, as they should be" : "which controller is which player (" + g_story + ")");
}
