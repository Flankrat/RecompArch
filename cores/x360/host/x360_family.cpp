// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// The Xbox 360 as a console family of RecompArch (x360_family.h; runtime/family/family.h, MIT).
// Batch 7 of the Xbox cores plan (Dec 2026). The game's library recomparch_x360.dll is ReXGlue's
// title app with the game's recompiled code (templates/family.cpp.in) plus this file; the hub
// child loads it and the game runs in the hub child's own process. Everything a player sees,
// hears and touches goes through the host (RaHost):
//
//   pictures     ReXGlue opens no window at all: the "recomparch-host" UI driver below has no
//                native window, so ReXGlue's graphics driver makes no swap chain, and ReXGlue's
//                frame export (patches/rexglue/0001 and 0002, rex/gpu/frame_export.h) hands every
//                title frame to host->present() as a shared image with a shared fence: Direct3D 12
//                (RA_FRAME_D3D12_FENCED) or, with the row x360.graphics_api = vulkan, Vulkan
//                (RA_FRAME_VULKAN_EXPORTED; on Windows into Direct3D 11 textures made here, see
//                VulkanTargets); RecompArch's compositor shows it inside the hub's window (or a
//                window of its own). ReXGlue renders on the host's graphics card ("adapter_luid").
//   sound        the "recomparch" audio driver (audio_meter_driver.h) pulls the final mix at
//                real-time pace, as in a muted program, and hands it to host->audio_push(): the
//                host applies the volume and mute and measures the level ("peak" on the hub's
//                status line); no audio device is opened here, muted or not
//   controllers  the "recomparch" input driver below reads host->pad() (the player's Xbox
//                controller mappings) and sends rumble to host->rumble()
//   logs         ReXGlue's log lines go to host->log() as "x360: <category>: <text>" (a sink of
//                ReXGlue's logger), and anything printed to this library's C runtime's stdout /
//                stderr (SDL, our own lines) goes there too, line by line; ReXGlue's own log file
//                is still written, in games\<Name>\logs
//   crashes      ReXGlue's exception handler takes only its own faults (guest memory, GPU
//                registers) and passes the rest on, so RecompArch's crash handler reports real
//                crashes; ReXGlue's own crash reporter shows no dialog; on_crash flushes the log
//   pause        the guest's threads are suspended through ReXGlue's kernel (KernelThread::
//                Suspend, which stops a thread only inside recompiled code or at its next kernel
//                call, never inside a host lock), and the title's audio is paused
//   folders      the game's saves (ReXGlue's app.user_root) are in the host's saves folder
//                (games\<Name>\saves), its shader caches in the host's cache folder and
//                ReXGlue's own log in games\<Name>\logs; saves the game's own program kept in its
//                folder (<program>\user) are moved there once (batch 8). ReXGlue's app.root stays
//                the program's folder (its config file)
//   settings     the hub's [x360] rows (x360_settings.h) and its shared ones (internal
//                resolution, rumble) are read with host->setting() and written into ReXGlue's
//                settings registry in OnConfigure (rows that can change while playing again in
//                apply_settings); the hub's pages are their only home (ReXGlue's settings overlay
//                never opens: this family has no window for it)
//   reset        in place: ReXGlue unloads the title and launches it again in this process
//                (rex::app::RequestTitleRestart), no new hub child
//
// Kinect (Free Riders) is not part of this file: the game's own hooks reach the host's motion
// service through game_host.h (batch 9), which FamilyOpen hands the host to.
#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS   // (getenv / freopen: used as the C standard has them)
#endif
#include "x360_family.h"

#include "audio_meter_driver.h"
#include "game_host.h"
#include "pad_players.h"
#include "x360_settings.h"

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
#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/ui/ui_driver.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstddef>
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
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <fcntl.h>
#include <io.h>
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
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

#if defined(_WIN32) || defined(__ANDROID__)
// The log pipe (Windows and Android; below): the read side's lines to the host
std::atomic<long> g_logBusy{0};   // 1 while the reader hands lines on (LogDrain)

void LogLine(char* line) {
  size_t n = std::strlen(line);
  while (n && (line[n - 1] == '\r' || line[n - 1] == '\n' || line[n - 1] == ' ')) line[--n] = 0;
  // (Android: the host's own "@@hub" lines for a desktop hub, which isn't there; platform.cpp's
  // Platform_ParentSend prints them to stdout, which is this pipe there)
  if (n && std::strncmp(line, "@@hub", 5) != 0) Log(RA_LOG_INFO, line);
}

// `have` bytes just read into buf (sizeof buf = size): every whole line to the host; the start of
// an unfinished one is kept at the front for the next read
void LogLines(char* buf, size_t size, size_t& have) {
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
  if (have == size - 1) {   // (a line longer than the buffer: in pieces)
    buf[have] = 0;
    LogLine(buf);
    have = 0;
  }
}
#endif

#ifdef _WIN32
// Anything printed with printf / fprintf by this library's C runtime (which ReXGlue's DLLs and
// SDL share: they all use the DLL C runtime) goes to a pipe; a thread hands each line to the
// host. The process's own standard handles stay what they were: in a hub child they are the
// hub's pipe, which the host's (static) C runtime writes its log and "@@hub" lines to, and a raw
// line of ours there would reach the hub without the "x360:" in front. (The same as the original
// Xbox's family, cores/xbox/host/family.c, batch 6, incl. its two fixes: the handles protected
// from close around _dup2, and a drain that never touches the pipe.)
HANDLE g_logRead = nullptr;

DWORD WINAPI LogThread(LPVOID) {
  static char buf[8192];
  size_t have = 0;
  for (;;) {
    DWORD n = 0;
    g_logBusy = 0;
    if (!ReadFile(g_logRead, buf + have, (DWORD)(sizeof(buf) - 1 - have), &n, nullptr) || !n) return 0;
    g_logBusy = 1;
    have += n;
    LogLines(buf, sizeof(buf), have);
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
#elif defined(__ANDROID__)
// Android: an app's stdout and stderr go nowhere (/dev/null), and the host writes its log to
// logcat and its log file, never to stdout. So, as on Windows, what this library, ReXGlue's and
// SDL print with printf / fprintf (one C library for the whole process here) goes to a pipe, and
// a thread hands each line to the host's log ("x360: ..."). The host's own "@@hub" lines that
// arrive there are dropped (LogLine).
int g_logRead = -1;

void LogThread() {
  static char buf[8192];
  size_t have = 0;
  for (;;) {
    g_logBusy = 0;
    const ssize_t n = read(g_logRead, buf + have, sizeof(buf) - 1 - have);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return;
    g_logBusy = 1;
    have += (size_t)n;
    LogLines(buf, sizeof(buf), have);
  }
}

bool LogStart() {
  if (g_logRead >= 0) return true;
  int fds[2];
  if (pipe2(fds, O_CLOEXEC) != 0) return false;
  std::fflush(stdout);
  std::fflush(stderr);
  dup2(fds[1], STDOUT_FILENO);
  dup2(fds[1], STDERR_FILENO);
  close(fds[1]);
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  std::setvbuf(stderr, nullptr, _IONBF, 0);
  g_logRead = fds[0];
  std::thread(LogThread).detach();
  return true;
}

// Waits (a third of a second at most) until the reader has been seen idle twice, 10 ms apart
void LogDrain() {
  if (g_logRead < 0) return;
  std::fflush(stdout);
  for (int i = 0, idle = 0; i < 33 && idle < 2; i++) {
    idle = g_logBusy ? 0 : idle + 1;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}
#else
// Linux: this library, ReXGlue's and the host share ONE C library and so one stdout, and the
// host's own log and "@@hub" lines go to stdout: pointing it at a pipe would take them with it.
// ReXGlue's lines reach the host through the logger's sink above (log.console=false: none are
// printed); what little else is printed (SDL's own messages) stays on the process's stdout.
bool LogStart() { return true; }
void LogDrain() {}
#endif

// ---------------------------------------------------------------- pictures
// ReXGlue's frame export: every title frame, on its guest output thread, as an image with the
// fence to wait on and the release fence to signal (rex/gpu/frame_export.h):
//   Direct3D 12 (patch 0001)  a Direct3D 12 image and two shared fences -> RA_FRAME_D3D12_FENCED
//   Vulkan (patch 0002)       on Windows, the Direct3D 11 textures and fences made below
//                             (VulkanTargets: ReXGlue imports them and copies each frame into one),
//                             elsewhere images and timeline semaphores ReXGlue exports as file
//                             descriptors -> RA_FRAME_VULKAN_EXPORTED with the handles' kind
//   through memory (patch 0030) a graphics card that can share neither images nor semaphores
//                             with another device (Mesa's software lavapipe, as in WSL): the
//                             pixels themselves -> RA_FRAME_CPU_BGRA8 (converted below)

// A frame through memory (ReXGlue's kHostMemory: the guest output's own format,
// VK_FORMAT_A2B10G10R10_UNORM_PACK32, i.e. red in the low 10 bits, then green, blue, 2 bits of
// alpha) as 8-bit blue, green, red, x for the host's compositor, which copies it during present():
// so the buffer is ours again right after
void PresentFromMemory(const rex::gpu::ExportedFrame& e) {
  constexpr uint32_t kA2B10G10R10 = 64;   // (VkFormat)
  if (e.format != kA2B10G10R10 || !e.pixels || e.row_pitch < e.width * 4) {
    static bool said = false;
    if (!said) Log(RA_LOG_WARN, "a frame through memory in format " + std::to_string(e.format) + " can't be shown");
    said = true;
    return;
  }
  static std::vector<uint32_t> bgra;   // (the guest output thread only)
  bgra.resize((size_t)e.width * e.height);
  for (uint32_t y = 0; y < e.height; y++) {
    const uint32_t* src = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(e.pixels) + (size_t)e.row_pitch * y);
    uint32_t* dst = bgra.data() + (size_t)e.width * y;
    for (uint32_t x = 0; x < e.width; x++) {
      const uint32_t p = src[x];
      // the top 8 of each 10 bits: red to bits 16-23, green to 8-15, blue to 0-7
      dst[x] = 0xFF000000u | (((p >> 2) & 0xFF) << 16) | (((p >> 12) & 0xFF) << 8) | ((p >> 22) & 0xFF);
    }
  }
  RaFrame f{};
  f.struct_size = sizeof(f);
  f.kind = RA_FRAME_CPU_BGRA8;
  f.width = e.width;
  f.height = e.height;
  f.aspect = e.display_aspect_x && e.display_aspect_y ? (float)e.display_aspect_x / (float)e.display_aspect_y : 0.0f;
  f.pixels = bgra.data();
  f.pitch = e.width * 4;
  f.done_us = e.submit_time_ns / 1000;
  const int r = g_host->present(g_host, &f);
  if (r != RA_OK) {
    static int said = 0;
    if (said++ < 3) Log(RA_LOG_WARN, "the hub could not take a frame (" + std::to_string(r) + ")");
  }
}

// (a frame's handle_type goes to the host as it is: family.h's RaHandleType keeps ReXGlue's numbers)
static_assert((uint32_t)rex::gpu::FrameHandleType::kD3DShared == RA_HANDLE_D3D_SHARED &&
                  (uint32_t)rex::gpu::FrameHandleType::kOpaqueWin32 == RA_HANDLE_OPAQUE_WIN32 &&
                  (uint32_t)rex::gpu::FrameHandleType::kOpaqueFd == RA_HANDLE_OPAQUE_FD &&
                  (uint32_t)rex::gpu::FrameHandleType::kAHardwareBuffer == RA_HANDLE_AHARDWAREBUFFER,
              "family.h RaHandleType and rex::gpu::FrameHandleType must keep the same numbers");

void FrameSink(const rex::gpu::ExportedFrame& e, void*) {
  if (!g_host) return;
  const bool vulkan = e.api == rex::gpu::FrameExportApi::kVulkan;
  if (e.api != rex::gpu::FrameExportApi::kD3D12 && !vulkan) {
    static bool said = false;
    if (!said) Log(RA_LOG_WARN, "frames from this graphics driver can't be handed to the hub");
    said = true;
    return;
  }
  // (the fields a ReXGlue with patch 0002 adds; a 0001-only ReXGlue gives Direct3D 12 frames only)
  const bool hasHandleType = e.struct_size >= offsetof(rex::gpu::ExportedFrame, driver_uuid) + sizeof(e.driver_uuid);
  const bool hasPixels = e.struct_size >= offsetof(rex::gpu::ExportedFrame, row_pitch) + sizeof(e.row_pitch);
  if (hasHandleType && hasPixels && e.handle_type == (uint32_t)rex::gpu::FrameHandleType::kHostMemory) {
    PresentFromMemory(e);
    return;
  }
  RaFrame f{};
  f.struct_size = sizeof(f);
  f.kind = vulkan ? RA_FRAME_VULKAN_EXPORTED : RA_FRAME_D3D12_FENCED;
  if (hasHandleType) {
    f.handle_type = e.handle_type;   // (RaHandleType: the same numbers as rex::gpu::FrameHandleType)
    f.format = e.format;
    f.memory_size = e.memory_size;
    std::memcpy(f.device_uuid, e.device_uuid, sizeof(f.device_uuid));
    std::memcpy(f.driver_uuid, e.driver_uuid, sizeof(f.driver_uuid));
  } else {
    f.handle_type = RA_HANDLE_D3D_SHARED;
    f.format = e.format;
  }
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

// The graphics card the host draws with ("adapter_luid", 16 hex digits = the LUID's 8 bytes in
// memory order; family.h), so ReXGlue renders on the same one and the host can open its images.
// False: the host didn't say (an older host, or Linux).
bool HostAdapter(uint8_t luid[8]) {
  const char* v = g_host ? g_host->setting(g_host, "adapter_luid") : nullptr;
  if (!v || std::strlen(v) != 16) return false;
  bool any = false;
  for (int i = 0; i < 8; i++) {
    unsigned byte = 0;
    if (std::sscanf(v + 2 * i, "%2x", &byte) != 1) return false;
    luid[i] = (uint8_t)byte;
    any |= byte != 0;
  }
  return any;
}

#ifdef _WIN32
// Vulkan frames on Windows. The compositor draws with Direct3D 11, which cannot open the memory
// or semaphores a Vulkan device exports. So it goes the other way round: this library makes the
// three images and the two fences with Direct3D 11 on the host's graphics card (shared by NT
// handles), and ReXGlue's Vulkan driver imports them (patch 0002's target provider:
// VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, a Direct3D fence as a timeline semaphore) and
// copies each frame into one of them. The frames then carry these handles back, and the
// compositor reads them exactly as Direct3D 12 frames (wait on the fence, copy, signal the
// release fence). Direct3D 11 is loaded at run time (no import library needed).
struct VulkanTargets {
  ID3D11Device* dev = nullptr;
  ID3D11Device5* dev5 = nullptr;
  ID3D11Texture2D* tex[rex::gpu::FrameTargets::kMaxImages] = {};
  HANDLE texHandle[rex::gpu::FrameTargets::kMaxImages] = {};
  ID3D11Fence* fence = nullptr;
  ID3D11Fence* release = nullptr;
  HANDLE fenceHandle = nullptr, releaseHandle = nullptr;

  // (the targets of the last size; the compositor keeps its own references to what it opened)
  void Free() {
    for (auto& t : tex) if (t) t->Release(), t = nullptr;
    for (auto& h : texHandle) if (h) CloseHandle(h), h = nullptr;
    if (fence) fence->Release(), fence = nullptr;
    if (release) release->Release(), release = nullptr;
    if (fenceHandle) CloseHandle(fenceHandle), fenceHandle = nullptr;
    if (releaseHandle) CloseHandle(releaseHandle), releaseHandle = nullptr;
  }
};
VulkanTargets g_targets;

// A Direct3D 11 device on the graphics card with that LUID (all zero: the first hardware one)
bool TargetsDevice(const uint8_t luid[8]) {
  if (g_targets.dev5) return true;
  using CreateFactoryFn = HRESULT(WINAPI*)(REFIID, void**);
  HMODULE dxgi = LoadLibraryW(L"dxgi.dll"), d3d11 = LoadLibraryW(L"d3d11.dll");
  auto createFactory = dxgi ? reinterpret_cast<CreateFactoryFn>(reinterpret_cast<void*>(GetProcAddress(dxgi, "CreateDXGIFactory1"))) : nullptr;
  auto createDevice = d3d11 ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(reinterpret_cast<void*>(GetProcAddress(d3d11, "D3D11CreateDevice"))) : nullptr;
  if (!createFactory || !createDevice) return false;
  IDXGIFactory1* factory = nullptr;
  IDXGIAdapter1* adapter = nullptr;
  bool anyLuid = false;
  for (int i = 0; i < 8; i++) anyLuid |= luid[i] != 0;
  if (anyLuid && SUCCEEDED(createFactory(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; i++) {
      DXGI_ADAPTER_DESC1 d{};
      if (SUCCEEDED(adapter->GetDesc1(&d)) && std::memcmp(&d.AdapterLuid, luid, 8) == 0) break;
      adapter->Release();
      adapter = nullptr;
    }
  }
  const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
  HRESULT hr = createDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1,
                            D3D11_SDK_VERSION, &g_targets.dev, nullptr, nullptr);
  if (adapter) adapter->Release();
  if (factory) factory->Release();
  if (SUCCEEDED(hr)) hr = g_targets.dev->QueryInterface(__uuidof(ID3D11Device5), reinterpret_cast<void**>(&g_targets.dev5));
  if (FAILED(hr)) {
    char why[64];
    std::snprintf(why, sizeof(why), " (0x%08lx)", (unsigned long)hr);
    Log(RA_LOG_ERROR, std::string("Vulkan frames: no Direct3D 11.4 device for the shared images") + why);
    return false;
  }
  return true;
}

// ReXGlue's Vulkan driver asks for images of the guest output's size (patch 0002, on its guest
// output thread, before the first frame and when the size changes; it has let go of the old ones)
bool MakeVulkanTargets(const rex::gpu::FrameTargetRequest& r, rex::gpu::FrameTargets& out, void*) {
  uint8_t luid[8] = {};
  if (!HostAdapter(luid)) std::memcpy(luid, r.adapter_luid, sizeof(luid));
  if (!TargetsDevice(luid)) return false;
  g_targets.Free();
  const uint32_t count = std::min<uint32_t>(r.image_count, rex::gpu::FrameTargets::kMaxImages);
  D3D11_TEXTURE2D_DESC td{};
  td.Width = r.width;
  td.Height = r.height;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = (DXGI_FORMAT)r.dxgi_format;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
  for (uint32_t i = 0; i < count; i++) {
    IDXGIResource1* res = nullptr;
    HRESULT hr = g_targets.dev->CreateTexture2D(&td, nullptr, &g_targets.tex[i]);
    if (SUCCEEDED(hr)) hr = g_targets.tex[i]->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void**>(&res));
    if (SUCCEEDED(hr)) hr = res->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &g_targets.texHandle[i]);
    if (res) res->Release();
    if (FAILED(hr)) {
      Log(RA_LOG_ERROR, "Vulkan frames: could not make a shared " + std::to_string(r.width) + "x" + std::to_string(r.height) + " image");
      g_targets.Free();
      return false;
    }
    out.image_handles[i] = g_targets.texHandle[i];
  }
  for (auto [f, h] : {std::pair{&g_targets.fence, &g_targets.fenceHandle}, std::pair{&g_targets.release, &g_targets.releaseHandle}}) {
    HRESULT hr = g_targets.dev5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, __uuidof(ID3D11Fence), reinterpret_cast<void**>(f));
    if (SUCCEEDED(hr)) hr = (*f)->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, h);
    if (FAILED(hr)) {
      Log(RA_LOG_ERROR, "Vulkan frames: could not make the shared fences");
      g_targets.Free();
      return false;
    }
  }
  out.handle_type = (uint32_t)rex::gpu::FrameHandleType::kD3DShared;
  out.images_are_d3d12 = 0;
  out.fence_handle = g_targets.fenceHandle;
  out.release_fence_handle = g_targets.releaseHandle;
  Log(RA_LOG_INFO, "Vulkan frames: " + std::to_string(count) + " shared " + std::to_string(r.width) + "x" +
                       std::to_string(r.height) + " images made for ReXGlue on the host's graphics card");
  return true;
}
#endif

#ifdef __ANDROID__
// Vulkan frames on Android (family.h revision 4). As on Windows, the images come from the host's
// side: here the host's compositor makes them itself (host->frame_targets: AHardwareBuffers,
// Android's own kind of shared image, which every phone's Vulkan driver imports, and two
// timeline semaphores as file descriptors), and ReXGlue's Vulkan driver imports them (patch
// 0040, FrameHandleType::kAHardwareBuffer) and copies each frame into one. The frames carry the
// same handles back (RA_HANDLE_AHARDWAREBUFFER = kAHardwareBuffer's number).

// Whether the host would make them (a request for 0 images only asks; nothing is made)
bool HostTargetsOffered() {
  if (!g_host || !RA_HAS_FIELD(RaHost, g_host, frame_targets) || !g_host->frame_targets) return false;
  RaFrameTargetRequest q{};
  q.struct_size = sizeof(q);
  RaFrameTargets t{};
  t.struct_size = sizeof(t);
  return g_host->frame_targets(g_host, &q, &t) == RA_OK;
}

// ReXGlue's Vulkan driver asks for images of the guest output's size (on its guest output thread,
// before the first frame and when the size changes; it has let go of the old ones). False:
// ReXGlue then hands its frames through memory (patch 0040), so the host still gets them.
bool MakeHostTargets(const rex::gpu::FrameTargetRequest& r, rex::gpu::FrameTargets& out, void*) {
  RaFrameTargetRequest q{};
  q.struct_size = sizeof(q);
  q.width = r.width;
  q.height = r.height;
  q.vk_format = r.vk_format;
  q.image_count = std::min<uint32_t>(r.image_count, rex::gpu::FrameTargets::kMaxImages);
  // (patch 0002's images: copied into, copied from, sampled)
  q.vk_usage = 0x1 /* TRANSFER_SRC */ | 0x2 /* TRANSFER_DST */ | 0x4 /* SAMPLED */;
  RaFrameTargets t{};
  t.struct_size = sizeof(t);
  const int result = g_host->frame_targets(g_host, &q, &t);
  const std::string size = std::to_string(r.width) + "x" + std::to_string(r.height);
  if (result != RA_OK || t.handle_type != RA_HANDLE_AHARDWAREBUFFER || t.image_count < q.image_count) {
    Log(RA_LOG_WARN, "Vulkan frames: the host made no " + size + " images (" + std::to_string(result) +
                         "); ReXGlue hands its frames through memory instead");
    return false;
  }
  out.handle_type = (uint32_t)rex::gpu::FrameHandleType::kAHardwareBuffer;
  for (uint32_t i = 0; i < q.image_count; i++) out.image_handles[i] = t.images[i];
  out.images_are_d3d12 = 0;
  out.fence_handle = t.fence_handle;
  out.release_fence_handle = t.release_fence_handle;
  Log(RA_LOG_INFO, "Vulkan frames: " + std::to_string(q.image_count) + " " + size +
                       " AHardwareBuffer images made by the host's compositor for ReXGlue");
  return true;
}
#endif

// The graphics driver ReXGlue runs the game with: the family's row "x360.graphics_api" (auto,
// d3d12 or vulkan; x360_settings.h, on the hub's Display > Xbox 360 page), or
// the test aid RECOMP_X360_GPU. auto: Direct3D 12 on Windows (the most tested), Vulkan elsewhere.
std::string GraphicsDriver() {
  std::string v;
  if (const char* env = std::getenv("RECOMP_X360_GPU"); env && *env) v = env;
  else if (const char* s = g_host->setting(g_host, "x360.graphics_api")) v = s;
  for (char& c : v) c = (char)std::tolower((unsigned char)c);
#ifdef _WIN32
  if (v == "vulkan") return "vulkan";
  return "d3d12";
#else
  return "vulkan";   // (ReXGlue has no Direct3D 12 here)
#endif
}
std::string g_gpuDriver = "d3d12";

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
// Controllers), and its test pads (runtime/input/test_pad.h), as ReXGlue's
// input driver "recomparch" (the name the pad bridge's driver had until batch 8). ReXGlue sees players, not ports:
// device n is player n for good, and which port plays as that player is pad_players.h's rule.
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
    std::lock_guard lock(lock_);
    const unsigned mask = Look();
    if (mask != mask_) {
      mask_ = mask;
      revision_++;
    }
    return revision_;
  }

  void EnumerateDevices(std::vector<rex::hid::PadDevice>& out) override {
    out.clear();
    std::lock_guard lock(lock_);
    const unsigned mask = Look();
    for (unsigned player = 0; player < 4; player++) {
      if (!(mask & (1u << player))) continue;
      rex::hid::PadDevice d;
      d.id = rex::hid::PadDeviceID{player + 1};   // (0 is no pad)
      d.name = "RecompArch controller " + std::to_string(player + 1);
      d.info.type = rex::hid::PadType::kX360;
      // (without it ReXGlue gives each new pad the first free place)
      d.identity.xinput_slot = static_cast<rex::i32>(player);
      out.push_back(std::move(d));
    }
  }

  rex::Result<rex::hid::PadState> GetDeviceState(rex::hid::PadDeviceID id) override {
    RaPad s;
    if (!ReadPlayer(id, s))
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
    if (!ReadPlayer(id, s))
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
    const int port = Port(id);
    if (port < 0) return rex::Err(rex::ErrorCategory::kNotFound, "recomparch: no such pad");
    g_host->rumble(g_host, (uint32_t)port, v.left_motor, v.right_motor);
    return rex::Ok();
  }

 private:
  int Port(rex::hid::PadDeviceID id) const {
    std::lock_guard lock(lock_);
    return id.value < 1 || id.value > 4 ? -1 : players_.PortOf((int)id.value - 1);
  }

  bool ReadPlayer(rex::hid::PadDeviceID id, RaPad& s) const {
    const int port = Port(id);
    return port >= 0 && ReadPad((unsigned)port, s);
  }

  // Looks at the four ports (lock_ is held): a bit for each player who has a controller
  unsigned Look() const {
    unsigned there = 0, used = 0;
    RaPad s;
    for (unsigned port = 0; port < 4; port++) {
      if (!ReadPad(port, s)) continue;
      there |= 1u << port;
      const auto pushed = [](int v) { return v > 16000 || v < -16000; };   // (half way: no worn stick rests there)
      if (s.buttons || s.lt > 64 || s.rt > 64 || pushed(s.lx) || pushed(s.ly) || pushed(s.rx) || pushed(s.ry)) used |= 1u << port;
    }
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    if (players_.Update(there, used, (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(now).count())) {
      const int first = players_.PortOf(0);
      if (first >= 0) Log(RA_LOG_INFO, "controllers: port " + std::to_string(first + 1) + " is player 1");
      // (the game stops player 1's motors there from now on: none may go on running at the port it had)
      for (unsigned port = 0; port < 4; port++) g_host->rumble(g_host, port, 0, 0);
    }
    return players_.Players();
  }

  mutable std::mutex lock_;   // (the game's threads and ReXGlue's read the pads)
  mutable recomparch::PadPlayers players_;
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
    // (no window messages here: the host's main thread keeps its window's events; this only
    // waits, a WakeUp ends the wait at once)
    std::unique_lock lock(wakeLock_);
    wakeCv_.wait_for(lock, std::chrono::milliseconds(timeout_ms < 50 ? timeout_ms : 50), [this] { return woken_; });
    woken_ = false;
#endif
    return true;
  }
  void WakeUp() override {
#ifdef _WIN32
    SetEvent(wake_);
#else
    {
      std::lock_guard lock(wakeLock_);
      woken_ = true;
    }
    wakeCv_.notify_one();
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
#else
  std::mutex wakeLock_;
  std::condition_variable wakeCv_;
  bool woken_ = false;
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

// ReXGlue's app.root: where the game's program keeps its files (its config file; until batch 8
// also its saves, logs and caches). The program (cores/x360/<program>.exe) uses its own folder
// when it can write there, else a per-user folder named after it (ReXGlue's GetAppRoot). This
// library lies in cores/x360/<program>/, one folder down.
fs::path AppRoot() {
  const fs::path programDir = ThisLibraryFolder().parent_path();
  if (rex::platform::IsDirectoryWritable(programDir)) return programDir;
  return rex::platform::GetUserConfigFolder(g_game.app_name);
}

// One of the host's folders (family.h RaPathKind); empty when the host can't give it
fs::path HostPath(RaPathKind kind) {
  char p[4096] = {};
  if (!g_host || g_host->path(g_host, kind, p, sizeof(p)) != RA_OK) return {};
  return fs::path(reinterpret_cast<const char8_t*>(p));
}

bool EmptyOrMissing(const fs::path& dir) {
  std::error_code ec;
  return !fs::exists(dir, ec) || fs::is_empty(dir, ec);
}

// Moves one file or folder; when that can't be done in one step (another drive), copies it and
// leaves the old one where it was (nothing is ever deleted). Returns what happened, for the log.
std::string MoveOrCopy(const fs::path& from, const fs::path& to) {
  std::error_code ec;
  fs::create_directories(to.parent_path(), ec);
  fs::rename(from, to, ec);
  if (!ec) return "moved";
  const std::string why = ec.message();
  ec.clear();
  fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::skip_existing, ec);
  return ec ? "NOT moved (" + why + "; copying failed too: " + ec.message() + ")" : "copied (" + why + "; the old one is kept)";
}

std::string U8(const fs::path& p) { return std::string(reinterpret_cast<const char*>(p.u8string().c_str())); }

// The saves the game's own program kept (ReXGlue's default app.user_root, <app.root>/user: saves,
// content packages, profiles, and the shader cache in user/cache) go to the host's folders once:
// everything but the cache into games\<Name>\saves, the cache into games\<Name>\cache. Only while
// the new folder is still empty, so nothing the family already saved is ever touched; the old
// folder is left in place (empty after a move).
void MoveOldSaves(const fs::path& root, const fs::path& saves, const fs::path& cache) {
  std::error_code ec;
  const fs::path old = root / "user";
  if (saves.empty() || !fs::is_directory(old, ec) || fs::is_empty(old, ec) || !EmptyOrMissing(saves)) return;
  int n = 0;
  std::vector<std::pair<fs::path, fs::path>> moves;   // (listed first: nothing moves while the folder is read)
  for (const fs::directory_entry& e : fs::directory_iterator(old, ec)) {
    if (e.path().filename() != "cache") {
      moves.emplace_back(e.path(), saves / e.path().filename());
      continue;
    }
    // the cache's entries into the host's cache folder, which exists already (the host makes the
    // folders it names): a folder can't be renamed onto an existing one, its entries can
    if (cache.empty() || !EmptyOrMissing(cache)) continue;
    std::error_code ec2;
    for (const fs::directory_entry& c : fs::directory_iterator(e.path(), ec2)) moves.emplace_back(c.path(), cache / c.path().filename());
  }
  for (const auto& [from, to] : moves) {
    Log(RA_LOG_INFO, "saves: " + U8(from) + " " + MoveOrCopy(from, to) + " to " + U8(to));
    n++;
  }
  Log(RA_LOG_INFO, "saves: the game's own program kept " + std::to_string(n) + " entries in " + U8(old) +
                       "; they are in " + U8(saves) + " from now on");
}

// ---------------------------------------------------------------- settings
// The hub's [x360] rows (x360_settings.h) and the ReXGlue setting each one is
struct RexRow {
  const char* key;
  const char* rex;
};
const RexRow kRexRows[] = {
    {"graphics_api", "gpu.driver"},
    {"anisotropy", "gpu.anisotropic_override"},
    {"antialiasing", "gpu.xenos.swap_post_effect"},
    {"readback_resolve", "gpu.xenos.readback_resolve"},
    {"language", "kernel.user_language"},
};

const RaSetting* RowOf(const char* key) {
  for (const RaSetting& s : kRaX360Settings)
    if (std::strcmp(s.key, key) == 0) return &s;
  return nullptr;
}

// A row's value in use (the hub's), else its default. graphics_api: the driver FamilyStart chose
// from it (GraphicsDriver: "auto" made concrete, the test aid RECOMP_X360_GPU), so ReXGlue's
// gpu.driver is always the one OnInit set the frame export up for
std::string RowValue(const RaSetting& row) {
  if (std::strcmp(row.key, "graphics_api") == 0) return g_gpuDriver;
  const std::string key = std::string("x360.") + row.key;
  const char* v = g_host ? g_host->setting(g_host, key.c_str()) : nullptr;
  return v ? v : row.def;
}

// The rows into ReXGlue's registry at the command line's layer (above its own config file and
// the environment, as the program's command line was): every row, or (while playing) the ones
// that can change then
void ApplyRows(rex::ISettingsRegistry& registry, bool liveOnly) {
  for (const RexRow& r : kRexRows) {
    const RaSetting* row = RowOf(r.key);
    if (!row || (liveOnly && !row->live)) continue;
    const std::string value = RowValue(*row);
    auto set = registry.SetText(rex::SettingLayer::kCommandLine, r.rex, value);
    if (set) Log(RA_LOG_INFO, std::string("settings: ") + r.rex + " = " + value + " (x360." + r.key + ")");
    else Log(RA_LOG_WARN, std::string("settings: ") + r.rex + " = " + value + " refused: " + set.error().GetDescription());
  }
}

// The rows' ReXGlue settings as its registry holds them now, read back, with the layer each value
// came from ("command line": the hub's; "file": ReXGlue's own config file...), for the log
void LogSettingsInUse() {
  static const char* const kLayers[] = {"default", "title", "file", "environment", "command line", "runtime", "lock"};
  std::string line = "settings in use:";
  for (const RexRow& r : kRexRows) {
    auto found = REX_SETTINGS().Find(r.rex);
    if (!found || !*found) continue;
    const rex::SettingEntry e = (*found)->GetEntry();
    const size_t layer = static_cast<size_t>(e.layer);
    line += std::string(" ") + r.rex + "=" + e.text + " (" + (layer < 7 ? kLayers[layer] : "?") + ")";
  }
  Log(RA_LOG_INFO, line);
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
  SetGameHost(host);   // (the game's own hooks reach the host from here on: game_host.h)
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
  // ReXGlue's start-up: where its files go and the drivers that talk to the host (the wiring of
  // this family: fixed, ReXGlue's start-up list); the player's settings come from the hub's pages
  // through host->setting() into ReXGlue's settings registry (OnConfigure below)
  const fs::path root = AppRoot();
  TakeOverOldFolder(root);
  // the driver (row x360.graphics_api or RECOMP_X360_GPU): OnInit picks the frame export by it,
  // OnConfigure hands the same value to ReXGlue's gpu.driver
  g_gpuDriver = GraphicsDriver();
  const fs::path saves = HostPath(RA_PATH_SAVES), cache = HostPath(RA_PATH_CACHE), game = HostPath(RA_PATH_GAME);
  MoveOldSaves(root, saves, cache);
  std::vector<std::string> args = {
      "--title.game_root=" + g_install,
      "--app.root=" + U8(root),
      "--ui.driver=recomparch-host",   // no window: the hub shows the pictures
      "--ui.fullscreen=false",
      "--hid.drivers=recomparch",      // the host's controllers
      "--hid.background_input=true",   // (the game never has a focused window of its own)
      "--apu.driver=recomparch",       // the final mix to the host (never "none": ReXGlue's APU then refuses to start)
      // the driver OnInit set the frame export up for (the row x360.graphics_api; OnConfigure puts
      // the same value at the same layer): wiring, so it is fixed before anything reads it
      "--gpu.driver=" + g_gpuDriver,
      // ReXGlue's gpu.vsync paces the console's vertical blank, i.e. the game's own speed: with no
      // window of ReXGlue's there is no swap chain to wait for, and off, the title ran as fast as
      // it could (first run, Dec 21: ~900 guest swaps a second). The player's VSync is the hub's
      // display's (the compositor / the hub present with it); the console always gets its 60 Hz.
      "--gpu.vsync=true",
      "--log.console=false",           // (the host's log has every line; the console is the hub's pipe)
  };
  // the game's folders (games\<Name>\): saves, content and profiles; shader caches; ReXGlue's log
  if (!saves.empty()) args.push_back("--app.user_root=" + U8(saves));
  if (!cache.empty()) args.push_back("--app.cache_root=" + U8(cache));
  if (!game.empty()) args.push_back("--app.log_root=" + U8(game / "logs"));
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
#else
  setenv("SDL_AUDIO_DRIVER", "dummy", 1);
  setenv("SDL_AUDIODRIVER", "dummy", 1);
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

// The hub saved its settings while the game plays: the rows that can change now (x360_settings.h
// "live"; the others wait for the next start, which the hub's page says)
int FamilyApplySettings(RaGame*) {
  if (!rex::kernel::GetProcessRuntime()) return RA_ERR_UNSUPPORTED;   // (before the title runs: OnConfigure takes them)
  ApplyRows(REX_SETTINGS(), true);
  LogSettingsInUse();
  return RA_OK;
}

// Back to power-on in this process: ReXGlue unloads the title and launches it again on its UI
// thread (rex::app::RequestTitleRestart; OnTitleExit does not run for it). A held game is let go
// first, so the unload finds no thread suspended. False when ReXGlue can't (no title yet, a
// restart already queued, shutting down): the hub then starts the game again itself.
int FamilyReset(RaGame*) {
  if (g_paused) FamilyPause(nullptr, 0);
  if (!rex::app::RequestTitleRestart()) {
    Log(RA_LOG_WARN, "reset: ReXGlue can't restart the title now");
    return RA_ERR_FAILED;
  }
  Log(RA_LOG_INFO, "reset: the title restarts in this process");
  return RA_OK;
}

const RaFamily kFamily = {
    sizeof(RaFamily), RA_FAMILY_ABI, "x360", "Xbox 360",
    kRaX360Settings, RA_X360_SETTING_COUNT,   // (x360_settings.h: the hub draws the same rows)
    FamilyProbe, FamilyOpen, FamilyStart, FamilyPause, FamilyState,
    FamilyReset,
    FamilyApplySettings,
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
  using SetAdapter = void (*)(const rex::u8*);
#ifdef _WIN32
  HMODULE gpu = GetModuleHandleW(L"rexgpu.dll");
  const auto find = [gpu](const char* name) { return gpu ? reinterpret_cast<void*>(GetProcAddress(gpu, name)) : nullptr; };
#else
  // (ReXGlue loads its module libraries without RTLD_GLOBAL, so the name isn't in the global
  // scope: rexgpu is asked for by its file name, which finds the copy already loaded)
  void* gpu = dlopen("librexgpu.so", RTLD_NOW | RTLD_NOLOAD);
  const auto find = [gpu](const char* name) {
    void* f = gpu ? dlsym(gpu, name) : nullptr;
    return f ? f : dlsym(RTLD_DEFAULT, name);
  };
#endif
  auto set = reinterpret_cast<SetSink>(find("rexgpu_set_frame_sink"));
  if (!set) {
    Log(RA_LOG_ERROR, "ReXGlue has no frame export (rexgpu_set_frame_sink): the game's pictures can't reach the hub");
    return;
  }
  // The host's graphics card (patch 0002): ReXGlue's Direct3D 12 adapter / Vulkan device on
  // automatic then picks that one, so the shared images can be opened by the compositor also on
  // a computer with two graphics cards (ReXGlue's own choice is the first hardware adapter).
  uint8_t luid[8] = {};
  if (HostAdapter(luid)) {
    if (auto adapter = reinterpret_cast<SetAdapter>(find("rexgpu_set_frame_export_adapter"))) {
      adapter(luid);
      char hex[17] = {};
      for (int i = 0; i < 8; i++) std::snprintf(hex + 2 * i, 3, "%02x", luid[i]);
      Log(RA_LOG_INFO, std::string("ReXGlue renders on the host's graphics card (LUID ") + hex + ")");
    } else {
      Log(RA_LOG_WARN, "ReXGlue can't be told the host's graphics card (no rexgpu_set_frame_export_adapter)");
    }
  }
#ifdef _WIN32
  // Vulkan on Windows: the images come from here (MakeVulkanTargets), Direct3D 11 textures the
  // compositor can open
  if (g_gpuDriver == "vulkan") {
    using SetProvider = void (*)(rex::gpu::FrameTargetProvider, void*);
    auto provider = reinterpret_cast<SetProvider>(find("rexgpu_set_frame_target_provider"));
    if (!provider) {
      Log(RA_LOG_ERROR, "ReXGlue has no Vulkan frame export (rexgpu_set_frame_target_provider): the game's pictures can't reach the hub");
      return;
    }
    provider(MakeVulkanTargets, nullptr);
  }
#else
  // How the frames reach the host (Vulkan; test aid RECOMP_X360_FRAMES):
  //   host    images the host made (Android: AHardwareBuffers, MakeHostTargets above)
  //   export  images ReXGlue makes and exports as file descriptors (patch 0002; Linux's way)
  //   memory  the pixels themselves (patch 0030; for a graphics driver that can't share)
  //   auto    Android: host when the host's compositor offers it, else memory (an Android host
  //           that can't share timeline semaphores for its own images can't import ReXGlue's
  //           either); Linux: export (ReXGlue falls back to memory by itself)
  // ReXGlue falls back to memory when the shared images can't be made (patch 0040).
  std::string frames = "auto";
  if (const char* env = std::getenv("RECOMP_X360_FRAMES"); env && *env) frames = env;
#ifdef __ANDROID__
  if (frames == "auto") frames = HostTargetsOffered() ? "host" : "memory";
  if (frames == "host") {
    using SetProvider = void (*)(rex::gpu::FrameTargetProvider, void*);
    if (auto provider = reinterpret_cast<SetProvider>(find("rexgpu_set_frame_target_provider")))
      provider(MakeHostTargets, nullptr);
    else
      frames = "memory";
  }
#else
  if (frames == "auto" || frames == "host") frames = "export";
#endif
  if (frames == "memory") setenv("REX_FRAME_EXPORT_READBACK", "1", 1);
  Log(RA_LOG_INFO, "Vulkan frames: " + frames + (frames == "host"     ? " (images the host makes)"
                                                 : frames == "memory" ? " (the pixels through memory)"
                                                                      : " (images ReXGlue exports)"));
#endif
  set(FrameSink, nullptr);
  Log(RA_LOG_INFO, "frame export on (" + g_gpuDriver + "): every title frame goes to the hub's compositor");
  // what ReXGlue took from the hub's settings, after its config file, environment and command
  // line all applied
  LogSettingsInUse();
}

void OnConfigure(rex::SettingsRegistry& registry) {
  // the hub's rows (x360_settings.h), then the settings every console shares that ReXGlue has:
  // the internal resolution (the hub's "xbox_scale") and whether the controller may rumble
  ApplyRows(registry, false);
  const std::string scale = std::to_string(std::clamp(std::atoi(Setting("xbox_scale", "1").c_str()), 1, 4));
  const std::string rumble = Setting("rumble", "1") == "0" ? "false" : "true";
  const std::pair<const char*, std::string> shared[] = {
      {"gpu.resolution_scale_x", scale}, {"gpu.resolution_scale_y", scale}, {"hid.vibration", rumble}};
  for (const auto& [name, value] : shared) {
    auto set = registry.SetText(rex::SettingLayer::kCommandLine, name, value);
    if (set) Log(RA_LOG_INFO, std::string("settings: ") + name + " = " + value);
    else Log(RA_LOG_WARN, std::string("settings: ") + name + " = " + value + " refused: " + set.error().GetDescription());
  }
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
