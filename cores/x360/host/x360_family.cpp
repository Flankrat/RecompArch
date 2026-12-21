// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// The Xbox 360 as a console family of RecompArch (x360_family.h; runtime/family/family.h, MIT).
// Batch 7 of the Xbox cores plan (Dec 2026). The game's library recomparch_x360.dll is ReXGlue's
// title app with the game's recompiled code (templates/family.cpp.in) plus this file; the hub
// child loads it and the game runs in the hub child's own process. Everything a player sees,
// hears and touches goes through the host (RaHost):
//
//   pictures     ReXGlue opens no window at all: the "recomparch-host" UI driver below has no
//                native window, so ReXGlue's graphics driver makes no swap chain, and ReXGlue's
//                frame export (patches/rexglue/0001, rex/gpu/frame_export.h) hands every title
//                frame to host->present() as a Direct3D 12 image with a shared fence; RecompArch's
//                compositor shows it inside the hub's window (or a window of its own)
//   sound        the "recomparch" audio driver (audio_meter_driver.h) pulls the final mix at
//                real-time pace, as in a muted program, and hands it to host->audio_push(): the
//                host applies the volume and mute and measures the level ("peak" on the hub's
//                status line); no audio device is opened here, muted or not
//   controllers  the "recomparch" input driver below reads host->pad() (the player's Xbox
//                controller mappings) and sends rumble to host->rumble()
//   logs         ReXGlue's log lines go to host->log() as "x360: <category>: <text>" (a sink of
//                ReXGlue's logger), and anything printed to this library's C runtime's stdout /
//                stderr (SDL, our own lines) goes there too, line by line; ReXGlue's own log file
//                is still written as before
//   crashes      ReXGlue's exception handler takes only its own faults (guest memory, GPU
//                registers) and passes the rest on, so RecompArch's crash handler reports real
//                crashes; ReXGlue's own crash reporter shows no dialog; on_crash flushes the log
//   pause        the guest's threads are suspended through ReXGlue's kernel (KernelThread::
//                Suspend, which stops a thread only inside recompiled code or at its next kernel
//                call, never inside a host lock), and the title's audio is paused
//   folders      the game keeps the files it had as its own program (its config, saves and logs
//                in the program's folder, ReXGlue's app.root), so the fallback program (pad
//                bridge, RECOMP_X360_FAMILY=0) and the library share them
//
// Kinect (Free Riders) is not part of this file: batch 9 brings body input through the host.
#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS   // (getenv / freopen: used as the C standard has them)
#endif
#include "x360_family.h"

#include "audio_meter_driver.h"

#include <rex/app/app.h>
#include <rex/driver_context.h>
#include <rex/driver_module.h>
#include <rex/gpu/frame_export.h>
#include <rex/gpu/graphics_system.h>
#include <rex/hid/input_driver.h>
#include <rex/kernel/object/kernel_thread.h>
#include <rex/kernel/thread_registry.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/logger.h>
#include <rex/module.h>
#include <rex/platform/file.h>
#include <rex/result.h>
#include <rex/ui/ui_driver.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

namespace recomparch::x360 {
namespace {

struct Game {
  int opened = 0;
};
Game g_gameState;
const RaHost* g_host = nullptr;
GameDescription g_game{};
RunTitle g_run = nullptr;
std::string g_install;   // the installed game (title.game_root)

void Log(RaLogLevel level, const std::string& text) {
  if (g_host) g_host->log(g_host, level, "x360", text.c_str());
}

// ---------------------------------------------------------------- the log
// ReXGlue's own lines: a sink of its logger, each line to the host as "x360: <category>: <text>"
class HostLogSink final : public rex::log::ILogSink {
 public:
  void Write(const rex::log::Message& m) override {
    if (!g_host) return;
    RaLogLevel level = RA_LOG_INFO;
    switch (m.level) {
      case rex::log::Level::kTrace:
      case rex::log::Level::kDev:
      case rex::log::Level::kDebug: level = RA_LOG_DEBUG; break;
      case rex::log::Level::kWarn: level = RA_LOG_WARN; break;
      case rex::log::Level::kError:
      case rex::log::Level::kCritical: level = RA_LOG_ERROR; break;
      default: break;
    }
    std::string line;
    if (!m.category.empty()) line.append(m.category).append(": ");
    line.append(m.text);
    g_host->log(g_host, level, "x360", line.c_str());
  }
  void Flush() override {}
};
HostLogSink g_logSink;

#ifdef _WIN32
// Anything printed with printf / fprintf by this library's C runtime (which ReXGlue's DLLs and
// SDL share: they all use the DLL C runtime) goes to a pipe; a thread hands each line to the
// host. The process's own standard handles stay what they were: in a hub child they are the
// hub's pipe, which the host's (static) C runtime writes its log and "@@hub" lines to, and a raw
// line of ours there would reach the hub without the "x360:" in front. (The same as the original
// Xbox's family, cores/xbox/host/family.c, batch 6, incl. its two fixes: the handles protected
// from close around _dup2, and a drain that never touches the pipe.)
HANDLE g_logRead = nullptr;
std::atomic<long> g_logBusy{0};

void LogLine(char* line) {
  size_t n = std::strlen(line);
  while (n && (line[n - 1] == '\r' || line[n - 1] == '\n' || line[n - 1] == ' ')) line[--n] = 0;
  if (n) Log(RA_LOG_INFO, line);
}

DWORD WINAPI LogThread(LPVOID) {
  static char buf[8192];
  size_t have = 0;
  for (;;) {
    DWORD n = 0;
    g_logBusy = 0;
    if (!ReadFile(g_logRead, buf + have, (DWORD)(sizeof(buf) - 1 - have), &n, nullptr) || !n) return 0;
    g_logBusy = 1;
    have += n;
    buf[have] = 0;
    char* start = buf;
    char* nl;
    while ((nl = std::strchr(start, '\n')) != nullptr) {
      *nl = 0;
      LogLine(start);
      start = nl + 1;
    }
    have = (size_t)(buf + have - start);
    std::memmove(buf, start, have);
    if (have == sizeof(buf) - 1) {   // (a line longer than the buffer: in pieces)
      buf[have] = 0;
      LogLine(buf);
      have = 0;
    }
  }
}

DWORD Protect(HANDLE h) {
  DWORD was = 0;
  if (!h || h == INVALID_HANDLE_VALUE || !GetHandleInformation(h, &was)) return (DWORD)-1;
  SetHandleInformation(h, HANDLE_FLAG_PROTECT_FROM_CLOSE, HANDLE_FLAG_PROTECT_FROM_CLOSE);
  return was;
}

void Unprotect(HANDLE h, DWORD was) {
  if (was != (DWORD)-1) SetHandleInformation(h, HANDLE_FLAG_PROTECT_FROM_CLOSE, was & HANDLE_FLAG_PROTECT_FROM_CLOSE);
}

bool LogStart() {
  HANDLE w = nullptr, out = GetStdHandle(STD_OUTPUT_HANDLE), err = GetStdHandle(STD_ERROR_HANDLE);
  if (!CreatePipe(&g_logRead, &w, nullptr, 1 << 16)) return false;
  const int fd = _open_osfhandle((intptr_t)w, _O_WRONLY | _O_BINARY);
  if (fd < 0) return false;
  std::fflush(stdout);
  std::fflush(stderr);
  // (a stream with no file behind it gets one first, so there is a descriptor to point at the pipe)
  if (_fileno(stdout) < 0) (void)std::freopen("NUL", "w", stdout);
  if (_fileno(stderr) < 0) (void)std::freopen("NUL", "w", stderr);
  const DWORD outWas = Protect(out), errWas = Protect(err);
  _dup2(fd, _fileno(stdout));
  _dup2(fd, _fileno(stderr));
  Unprotect(out, outWas);
  Unprotect(err, errWas);
  _close(fd);
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::setvbuf(stderr, nullptr, _IONBF, 0);
  SetStdHandle(STD_OUTPUT_HANDLE, out);
  SetStdHandle(STD_ERROR_HANDLE, err);
  CloseHandle(CreateThread(nullptr, 0, LogThread, nullptr, 0, nullptr));
  return true;
}

// Waits (a third of a second at most) until the reader has been seen idle twice, 10 ms apart
void LogDrain() {
  if (!g_logRead) return;
  for (int i = 0, idle = 0; i < 33 && idle < 2; i++) {
    idle = g_logBusy ? 0 : idle + 1;
    Sleep(10);
  }
}
#else
bool LogStart() { return true; }
void LogDrain() {}
#endif

// ---------------------------------------------------------------- pictures
// ReXGlue's frame export: every title frame, on its guest output thread, as a Direct3D 12 image
// with the fence to wait on and the release fence to signal (rex/gpu/frame_export.h)
void FrameSink(const rex::gpu::ExportedFrame& e, void*) {
  if (!g_host) return;
  if (e.api != rex::gpu::FrameExportApi::kD3D12) {
    static bool said = false;
    if (!said) Log(RA_LOG_WARN, "frames from this graphics driver can't be handed to the hub yet (Vulkan: batch 7b)");
    said = true;
    return;
  }
  RaFrame f{};
  f.struct_size = sizeof(f);
  f.kind = RA_FRAME_D3D12_FENCED;
  f.width = e.width;
  f.height = e.height;
  f.aspect = e.display_aspect_x && e.display_aspect_y ? (float)e.display_aspect_x / (float)e.display_aspect_y : 0.0f;
  f.shared_handle = e.image_handle;
  f.fence_handle = e.fence_handle;
  f.fence_value = e.fence_value;
  f.done_us = e.submit_time_ns / 1000;
  f.release_fence_handle = e.release_fence_handle;
  f.generation = e.generation;
  const int r = g_host->present(g_host, &f);
  if (r != RA_OK) {
    static int said = 0;
    if (said++ < 3) Log(RA_LOG_WARN, "the hub could not take a frame (" + std::to_string(r) + ")");
  }
}

// ---------------------------------------------------------------- sound
void MixSink(const float* samples, uint32_t frames, uint32_t channels, uint32_t rate) {
  if (!g_host) return;
  RaAudioBlock b{};
  b.struct_size = sizeof(b);
  b.format = RA_SAMPLES_F32;
  b.samples = samples;
  b.frames = frames;
  b.channels = channels;
  b.rate = rate;
  g_host->audio_push(g_host, &b);
}

// ---------------------------------------------------------------- controllers
bool ReadPad(unsigned port, RaPad& p) {
  p = RaPad{};
  p.struct_size = sizeof(p);
  return g_host && port < 4 && g_host->pad(g_host, port, &p) == RA_OK && p.connected;
}

// The four ports of the host's Xbox controller mappings (Options > Controllers > Xbox
// Controllers), and its test pads (RECOMP_BRIDGE_SCRIPT / RECOMP_BRIDGE_TEST), as ReXGlue's
// input driver "recomparch" (the program's pad bridge driver has the same name and shape)
class HostPadDriver final : public rex::hid::IInputDriver {
 public:
  std::string_view GetName() const override { return "recomparch"; }

  rex::Result<void> Initialize(rex::IDriverContext&) override {
    if (!g_host) return rex::Err(rex::ErrorCategory::kNotFound, "recomparch: not inside RecompArch's hub child");
    return rex::Ok();
  }

  void Shutdown() override {
    for (unsigned port = 0; port < 4; port++) g_host->rumble(g_host, port, 0, 0);
  }

  rex::u64 GetDeviceRevision() const override {
    const unsigned mask = Mask();
    if (mask != mask_) {
      mask_ = mask;
      revision_++;
    }
    return revision_;
  }

  void EnumerateDevices(std::vector<rex::hid::PadDevice>& out) override {
    out.clear();
    const unsigned mask = Mask();
    for (unsigned port = 0; port < 4; port++) {
      if (!(mask & (1u << port))) continue;
      rex::hid::PadDevice d;
      d.id = rex::hid::PadDeviceID{port + 1};   // (0 is no pad)
      d.name = "RecompArch controller " + std::to_string(port + 1);
      d.info.type = rex::hid::PadType::kX360;
      out.push_back(std::move(d));
    }
  }

  rex::Result<rex::hid::PadState> GetDeviceState(rex::hid::PadDeviceID id) override {
    RaPad s;
    if (id.value < 1 || !ReadPad((unsigned)id.value - 1, s))
      return rex::Err<rex::hid::PadState>(rex::ErrorCategory::kNotFound, "recomparch: pad gone");
    rex::hid::PadState p;
    p.buttons = s.buttons;
    p.left_trigger = s.lt;
    p.right_trigger = s.rt;
    p.thumb_lx = s.lx;
    p.thumb_ly = s.ly;
    p.thumb_rx = s.rx;
    p.thumb_ry = s.ry;
    return p;
  }

  rex::Result<rex::hid::PadCapabilities> GetDeviceCapabilities(rex::hid::PadDeviceID id) override {
    RaPad s;
    if (id.value < 1 || !ReadPad((unsigned)id.value - 1, s))
      return rex::Err<rex::hid::PadCapabilities>(rex::ErrorCategory::kNotFound, "recomparch: pad gone");
    // a standard wired Xbox 360 controller: every button and axis, both motors
    rex::hid::PadCapabilities c;
    c.subtype = 0x01;
    c.supported.buttons = 0xF7FF;
    c.supported.left_trigger = c.supported.right_trigger = 0xFF;
    c.supported.thumb_lx = c.supported.thumb_ly = c.supported.thumb_rx = c.supported.thumb_ry = -64;
    c.motors.left_motor = c.motors.right_motor = 0xFFFF;
    return c;
  }

  rex::Result<void> SetDeviceVibration(rex::hid::PadDeviceID id, const rex::hid::PadVibration& v) override {
    if (id.value < 1 || id.value > 4) return rex::Err(rex::ErrorCategory::kNotFound, "recomparch: no such pad");
    g_host->rumble(g_host, (uint32_t)id.value - 1, v.left_motor, v.right_motor);
    return rex::Ok();
  }

 private:
  static unsigned Mask() {
    unsigned mask = 0;
    RaPad s;
    for (unsigned port = 0; port < 4; port++)
      if (ReadPad(port, s)) mask |= 1u << port;
    return mask;
  }
  mutable unsigned mask_ = 0;
  mutable rex::u64 revision_ = 1;
};

class HostPadModule final : public rex::Module, public rex::IDriverModule {
 public:
  REX_MODULE_NAME("rexhid-recomparch")
  REX_SERVES(rex::IDriverModule)

  std::span<const rex::DriverRegistration> GetDrivers() const override {
    static const rex::DriverRegistration kDrivers[] = {
        {rex::DriverType::kInput, "recomparch", rex::GraphicsFamily::kNone,
         []() -> std::unique_ptr<rex::IDriver> { return std::make_unique<HostPadDriver>(); }},
    };
    return kDrivers;
  }
};

// ---------------------------------------------------------------- the "window"
// ReXGlue's UI driver "recomparch-host": no native window (so no swap chain: the pictures go
// through the frame export), the size and focus of the place the host shows the game in, never
// a dialog (a message box becomes a log line and a notice over the game), and the thread's
// window messages are delivered while ReXGlue's UI loop waits (the host's own hidden window was
// made on this same thread). Grown from the batch 3 spike's headless driver (headless_ui_driver.h).
class HostUIDriver final : public rex::ui::IUIDriver {
 public:
  HostUIDriver() {
#ifdef _WIN32
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
#endif
  }
  ~HostUIDriver() {
#ifdef _WIN32
    if (wake_) CloseHandle(wake_);
#endif
  }
  std::string_view GetName() const override { return "recomparch-host"; }
  rex::Result<void> Initialize(rex::IDriverContext&) override { return rex::Ok(); }
  void Shutdown() override {}

  // true: a title app refuses a UI driver without a display ("the app needs a window")
  bool HasDisplay() const override { return true; }
  rex::Result<void> OpenWindow(const rex::ui::WindowConfig&) override { return rex::Ok(); }
  void CloseUIWindow() override {}
  void SetTitle(std::string_view) override {}
  void SetSize(rex::u32, rex::u32) override {}
  void SetLimits(rex::u32, rex::u32, rex::ui::AspectRatio) override {}
  void SetFullscreen(bool, bool, rex::i32, rex::u32, rex::u32) override {}   // (the hub's F11 / menu)
  void RaiseWindow() override {}
  void SetCursorShape(bool, rex::ui::CursorShape) override {}
  void SetPointerMode(rex::PointerMode) override {}
  void CaptureMouse(bool) override {}
  rex::f32 GetContentScale() const override { return 1.0f; }
  rex::ui::WindowSize GetWindowSize() const override {
    const RaFrameTarget t = Target();
    return {t.width ? t.width : 1280u, t.height ? t.height : 720u};
  }
  bool HasFocus() const override { return Target().focused != 0; }
  void SetTextInputActive(bool) override {}
  rex::Result<rex::NativeWindow> GetNativeWindow() const override {
    return rex::Err<rex::NativeWindow>(rex::ErrorCategory::kNotFound, "recomparch-host: the hub shows the pictures");
  }
  bool WaitEvents(rex::ui::IUIEventListener&, rex::u32 timeout_ms) override {
#ifdef _WIN32
    MsgWaitForMultipleObjects(1, &wake_, FALSE, std::min<rex::u32>(timeout_ms, 50), QS_ALLINPUT);
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT) {
        Log(RA_LOG_INFO, "the window asked to quit");
        rex::app::RequestShutdown(0);
        return false;
      }
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms < 50 ? timeout_ms : 50));
#endif
    return true;
  }
  void WakeUp() override {
#ifdef _WIN32
    SetEvent(wake_);
#endif
  }
  rex::Result<rex::u32> ShowMessageBox(rex::MessageType, std::string_view title, std::string_view body,
                                       std::span<const std::string>) override {
    const std::string t(title), b(body);
    Log(RA_LOG_WARN, "message box (not shown): " + t + ": " + b);
    if (g_host) g_host->notice(g_host, RA_NOTICE_WARNING, t.c_str(), b.c_str());
    return 0u;
  }
  rex::Result<std::vector<std::filesystem::path>> ShowFileDialog(const rex::ui::FileDialogConfig&) override {
    return rex::Err<std::vector<std::filesystem::path>>(rex::ErrorCategory::kNotFound, "recomparch-host: no file dialog");
  }
  std::vector<rex::ui::Monitor> GetDisplays() override {
    rex::ui::Monitor m;
    m.name = "RecompArch";
    m.width = 1920;
    m.height = 1080;
    m.refresh_rate = 60;
    return {m};
  }
  std::vector<rex::platform::HostLocale> GetPreferredLocales() override { return {}; }
  std::string GetClipboardText() override { return {}; }
  void SetClipboardText(std::string_view) override {}

 private:
  static RaFrameTarget Target() {
    RaFrameTarget t{};
    t.struct_size = sizeof(t);
    if (!g_host || g_host->frame_target(g_host, &t) != RA_OK) t = RaFrameTarget{};
    return t;
  }
#ifdef _WIN32
  HANDLE wake_ = nullptr;
#endif
};

class HostUIModule final : public rex::Module, public rex::IDriverModule {
 public:
  REX_MODULE_NAME("rexui-recomparch-host")
  REX_SERVES(rex::IDriverModule)

  std::span<const rex::DriverRegistration> GetDrivers() const override {
    static const rex::DriverRegistration kDrivers[] = {
        {rex::DriverType::kUI, "recomparch-host", rex::GraphicsFamily::kNone,
         []() -> std::unique_ptr<rex::IDriver> { return std::make_unique<HostUIDriver>(); }},
    };
    return kDrivers;
  }
};

// ---------------------------------------------------------------- pause
std::mutex g_pauseLock;
std::atomic<bool> g_paused{false};
std::vector<rex::kernel::ThreadPin> g_held;   // (pins keep the held threads' objects alive)

int FamilyPause(RaGame*, int paused) {
  std::lock_guard lock(g_pauseLock);
  if ((paused != 0) == g_paused.load()) return RA_OK;
  rex::kernel::TitleRuntime* runtime = rex::kernel::GetProcessRuntime();
  if (!runtime) return RA_ERR_FAILED;   // (no title running yet)
  if (paused) {
    // Every guest thread, through ReXGlue's kernel: Suspend stops a thread right away only when
    // it is in recompiled code, else at its next kernel call, so no thread is ever held in the
    // middle of a host lock (the heap's, the logger's, a driver's)
    runtime->SetAudioPaused(true);
    for (auto& thread : runtime->GetThreadRegistry().All()) {
      if (!thread || !thread->IsGuestThread() || !thread->IsRunning()) continue;
      if (thread->Suspend() == rex::kernel::X_STATUS_SUCCESS) g_held.push_back(std::move(thread));
    }
    g_paused = true;
    Log(RA_LOG_INFO, "paused (" + std::to_string(g_held.size()) + " guest threads held)");
  } else {
    for (auto& thread : g_held) (void)thread->Resume();
    g_held.clear();
    runtime->SetAudioPaused(false);
    g_paused = false;
    Log(RA_LOG_INFO, "resumed");
  }
  return RA_OK;
}

RaRunState FamilyState(RaGame*) { return g_paused ? RA_STATE_PAUSED : RA_STATE_RUNNING; }

// ---------------------------------------------------------------- status
// The title's own frame rate for the hub's status line ("title 60.0 fps"): the host's "fps" is
// what it showed; the two differ when frames were skipped on the way
int FamilyStatus(RaGame*, char* out, size_t outSize) {
  static rex::u64 lastFrames = 0;
  static bool first = true;
  static auto last = std::chrono::steady_clock::now();
  auto* graphics = REX_INTERFACE(rex::gpu::IGraphicsSystem);
  if (!graphics || !out || !outSize) return RA_ERR_UNSUPPORTED;
  const rex::u64 frames = graphics->GetFrameStats().frame_count;
  const auto now = std::chrono::steady_clock::now();
  if (std::exchange(first, false)) {   // (the first call only starts counting)
    lastFrames = frames;
    last = now;
    return RA_ERR_UNSUPPORTED;
  }
  const double secs = std::max(std::chrono::duration<double>(now - last).count(), 0.001);
  std::snprintf(out, outSize, "title %.1f fps", (double)(frames - lastFrames) / secs);
  lastFrames = frames;
  last = now;
  return RA_OK;
}

// ---------------------------------------------------------------- folders
fs::path ThisLibraryFolder() {
#ifdef _WIN32
  HMODULE self = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&ThisLibraryFolder), &self)) {
    wchar_t path[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameW(self, path, MAX_PATH * 4);
    if (n && n < MAX_PATH * 4) return fs::path(path).parent_path();
  }
  return {};
#else
  Dl_info info{};
  if (dladdr(reinterpret_cast<void*>(&ThisLibraryFolder), &info) && info.dli_fname) return fs::path(info.dli_fname).parent_path();
  return {};
#endif
}

// ReXGlue's app.root: where the game's program keeps its files, so both share them.
// The program (cores/x360/<program>.exe) uses its own folder when it can write there, else a
// per-user folder named after it (ReXGlue's GetAppRoot); started by RecompArch where the
// user's folder isn't the exe's (a Linux AppImage), <user folder>/cores/x360 (runtime/
// external.cpp External_Args). This library lies in cores/x360/<program>/, one folder down.
fs::path AppRoot() {
  const fs::path programDir = ThisLibraryFolder().parent_path();
  char user[4096] = {};
  std::error_code ec;
  if (g_host->path(g_host, RA_PATH_LOGS, user, sizeof(user)) == RA_OK &&
      fs::weakly_canonical(fs::path(reinterpret_cast<const char8_t*>(user)), ec) !=
          fs::weakly_canonical(rex::platform::GetExecutableFolder(), ec))
    return fs::path(reinterpret_cast<const char8_t*>(user)) / "cores" / programDir.filename();
  if (rex::platform::IsDirectoryWritable(programDir)) return programDir;
  return rex::platform::GetUserConfigFolder(g_game.app_name);
}

// A renamed program's per-user folder (the recipe's old_app_names), taken over once, with the
// rules of the program's own start-up (templates/main.cpp.in): only the old one -> renamed; both
// -> the old one left alone; neither -> nothing. Nothing is deleted or merged.
void TakeOverOldFolder(const fs::path& root) {
  std::error_code ec;
  const fs::path target = rex::platform::GetUserConfigFolder(g_game.app_name);
  if (target.empty() || root != target || fs::exists(target, ec)) return;
  for (const char* const* old = g_game.old_app_names; old && *old; ++old) {
    const fs::path from = rex::platform::GetUserConfigFolder(*old);
    if (from.empty() || from == target || !fs::is_directory(from, ec)) continue;
    fs::rename(from, target, ec);
    Log(RA_LOG_INFO, std::string("program renamed from ") + *old + " to " + g_game.app_name + ": its folder " +
                         reinterpret_cast<const char*>(from.u8string().c_str()) +
                         (ec ? " could not be moved: " + ec.message() : std::string(" was moved")));
    return;
  }
}

// ---------------------------------------------------------------- test aid
// RECOMP_X360_TEST_CRASH_AFTER=<seconds>: a real access violation in this library after that
// long, to prove that RecompArch's crash handler reports it (ReXGlue's exception handler passes
// it on: it isn't a guest memory or GPU register fault) and that the hub survives. Not for players.
void CrashLater(int secs) {
  std::thread([secs] {
    std::this_thread::sleep_for(std::chrono::seconds(secs));
    Log(RA_LOG_INFO, "RECOMP_X360_TEST_CRASH_AFTER: crashing on purpose now");
    LogDrain();
    *reinterpret_cast<volatile int*>(static_cast<uintptr_t>(8)) = 0;
  }).detach();
}

// ---------------------------------------------------------------- the family table
std::string Setting(const char* key, const char* fallback) {
  const char* v = g_host->setting(g_host, key);
  return v ? v : fallback;
}

int FamilyProbe(const RaHost*, const RaGameInfo* game) {
  return game && game->core && std::strcmp(game->core, "core_x360") == 0 ? 1 : 0;
}

RaGame* FamilyOpen(const RaHost* host, const RaGameInfo* game, char* err, size_t errSize) {
  g_host = host;
  if (!LogStart()) Log(RA_LOG_WARN, "its printed lines can't be redirected; they go to standard output");
  // ReXGlue's logger: every line it kept so far, then every new one, to the host
  static auto sinkGuard = REX_LOGGER().AddSink(g_logSink);
  (void)sinkGuard;
  g_install = game && game->install_dir ? game->install_dir : "";
  std::error_code ec;
  if (g_install.empty() || !fs::is_regular_file(fs::path(reinterpret_cast<const char8_t*>(g_install.c_str())) / "default.xex", ec)) {
    std::snprintf(err, errSize, "no default.xex in %s", g_install.c_str());
    return nullptr;
  }
  g_gameState.opened = 1;
  return reinterpret_cast<RaGame*>(&g_gameState);
}

int FamilyStart(RaGame*) {
  // ReXGlue's settings, as the program gets them on its command line from RecompArch
  // (runtime/external.cpp External_Args), with the drivers that talk to the host
  const fs::path root = AppRoot();
  TakeOverOldFolder(root);
  const bool on = [](const std::string& v) { return v == "1" || v == "true"; }(Setting("rumble", "1"));
  const int scale = std::clamp(std::atoi(Setting("xbox_scale", "1").c_str()), 1, 4);
  std::vector<std::string> args = {
      "--title.game_root=" + g_install,
      "--app.root=" + std::string(reinterpret_cast<const char*>(root.u8string().c_str())),
      "--ui.driver=recomparch-host",   // no window: the hub shows the pictures
      "--ui.fullscreen=false",
      "--hid.drivers=recomparch",      // the host's controllers
      "--hid.background_input=true",   // (the game never has a focused window of its own)
      "--apu.driver=recomparch",       // the final mix to the host (never "none": ReXGlue's APU then refuses to start)
      "--gpu.driver=d3d12",            // (the frame export has Direct3D 12 only; Vulkan: batch 7b)
      // ReXGlue's gpu.vsync paces the console's vertical blank, i.e. the game's own speed: with no
      // window of ReXGlue's there is no swap chain to wait for, and off, the title ran as fast as
      // it could (first run, Dec 21: ~900 guest swaps a second). The player's VSync is the hub's
      // display's (the compositor / the hub present with it); the console always gets its 60 Hz.
      "--gpu.vsync=true",
      "--gpu.resolution_scale_x=" + std::to_string(scale),
      "--gpu.resolution_scale_y=" + std::to_string(scale),
      std::string("--hid.vibration=") + (on ? "true" : "false"),
      "--log.console=false",           // (the host's log has every line; the console is the hub's pipe)
  };
  for (const char* const* s = g_game.program_settings; s && *s; ++s) args.push_back(std::string("--") + *s);
  // test aid: more ReXGlue settings, separated by spaces (RECOMP_X360_ARGS="--log.level=debug")
  if (const char* extra = std::getenv("RECOMP_X360_ARGS")) {
    std::string e(extra);
    for (size_t at = 0; at < e.size();) {
      size_t sp = e.find(' ', at);
      if (sp == std::string::npos) sp = e.size();
      if (sp > at) args.push_back(e.substr(at, sp - at));
      at = sp + 1;
    }
  }
  std::string line;
  for (const std::string& a : args) line += " " + a;
  Log(RA_LOG_INFO, std::string("starting ") + g_game.title + " in this process:" + line);

  SetAudioMixSink(MixSink);
#ifdef _WIN32
  // (no SDL audio anywhere, also if something opened it: the host owns the sound)
  _putenv_s("SDL_AUDIO_DRIVER", "dummy");
  _putenv_s("SDL_AUDIODRIVER", "dummy");
#endif
  if (const char* crash = std::getenv("RECOMP_X360_TEST_CRASH_AFTER"); crash && std::atoi(crash) > 0) CrashLater(std::atoi(crash));

  int code = 1;
  try {
    code = g_run(rex::CLIArgList::Parse(std::span<const std::string>(args)));
  } catch (const std::exception& e) {
    Log(RA_LOG_ERROR, std::string("ReXGlue stopped with an exception: ") + e.what());
  } catch (...) {
    Log(RA_LOG_ERROR, "ReXGlue stopped with an exception");
  }
  Log(code == 0 ? RA_LOG_INFO : RA_LOG_WARN, std::string(g_game.title) + " ended (exit code " + std::to_string(code) + ")");
  REX_LOGGER().Flush();
  LogDrain();
  return code == 0 ? RA_OK : RA_ERR_FAILED;
}

// Quick: the hub ends the process right after (forcibly after 2 s)
int FamilyStop(RaGame*) {
  REX_LOGGER().Flush();
  LogDrain();
  return RA_OK;
}

void FamilyOnCrash(RaGame*) {
  REX_LOGGER().Flush();   // ("safe from a crash handler": rex/logging/logger.h)
  LogDrain();
}

const RaFamily kFamily = {
    sizeof(RaFamily), RA_FAMILY_ABI, "x360", "Xbox 360",
    nullptr, 0,       // settings rows: batch 8
    FamilyProbe, FamilyOpen, FamilyStart, FamilyPause, FamilyState,
    nullptr,          // reset: the hub starts the game again (ReXGlue 0.15's RequestTitleRestart could do it in place later)
    nullptr,          // apply_settings: nothing it can change while playing yet (batch 8)
    FamilyStop,
    FamilyStatus,
    nullptr,          // audio_pull: it pushes
    FamilyOnCrash,
};

}  // namespace

const RaFamily* Family(uint32_t host_abi, const GameDescription& game, RunTitle run) {
  if (host_abi != RA_FAMILY_ABI) return nullptr;
  g_game = game;
  g_run = run;
  return &kFamily;
}

void RegisterModules(std::vector<rex::IModule*>& modules) {
  static HostPadModule pad;
  static HostUIModule ui;
  modules.push_back(&pad);
  modules.push_back(&RecompArchAudioModule());
  modules.push_back(&ui);
}

void OnInit() {
  // ReXGlue's frame export (patches/rexglue/0001): set before the title launches, so its
  // graphics driver makes a presenter with no window that still refreshes the guest output.
  // rexgpu is one of ReXGlue's module libraries, loaded by now; its C entry is looked up by name
  // (the SDK has no rexgpu link target).
  using SetSink = void (*)(rex::gpu::FrameSinkCallback, void*);
  SetSink set = nullptr;
#ifdef _WIN32
  if (HMODULE gpu = GetModuleHandleW(L"rexgpu.dll")) set = reinterpret_cast<SetSink>(reinterpret_cast<void*>(GetProcAddress(gpu, "rexgpu_set_frame_sink")));
#else
  set = reinterpret_cast<SetSink>(dlsym(RTLD_DEFAULT, "rexgpu_set_frame_sink"));
#endif
  if (!set) {
    Log(RA_LOG_ERROR, "ReXGlue has no frame export (rexgpu_set_frame_sink): the game's pictures can't reach the hub");
    return;
  }
  set(FrameSink, nullptr);
  Log(RA_LOG_INFO, "frame export on: every title frame goes to the hub's compositor");
}

void OnTitleExit(int code) {
  Log(RA_LOG_INFO, "the game ended by itself (exit code " + std::to_string(code) + ")");
  rex::app::RequestShutdown(code);
}

rex::platform::CrashReporterOptions CrashOptions() {
  rex::platform::CrashReporterOptions o;
  o.app_name = g_game.app_name ? g_game.app_name : "";
  o.show_dialog = false;
  return o;
}

}  // namespace recomparch::x360
