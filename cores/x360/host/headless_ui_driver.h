// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// A ReXGlue UI driver with no window at all, "recomparch-headless", compiled into each game's
// program as a module of its own ("rexui-recomparch-headless") and selected only with
// --ui.driver=recomparch-headless; started any other way the program keeps ReXGlue's SDL3 window.
//
// Why: ReXGlue's title app refuses --ui.driver=none ("no UI driver is available"), so this is the
// smallest UI driver that lets a game run without a window. ReXGlue's graphics module then never
// gets a native window (no swap chain), and the frames reach a host only through the frame
// export (cores/x360/patches/rexglue/0001, rex/gpu/frame_export.h, its headless presenter path).
// Proven in the batch 3 spike (Free Riders, 6600 frames exported with no window, Dec 18 2026);
// carried to ReXGlue 0.15 in batch 5 (Dec 19 2026). Batch 7's "recomparch-host" UI driver grew
// from this (x360_family.cpp: the hub area's size and focus instead of fixed values, message
// boxes to the hub's log and notices, never a dialog); this one stays for the program as a test aid.
//
// Use: return &RecompArchHeadlessUIModule() from the title app's OnRegisterModules
// (templates/main.cpp.in).
#pragma once

#include <rex/driver_module.h>
#include <rex/module.h>
#include <rex/result.h>
#include <rex/ui/ui_driver.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace recomparch {

class HeadlessUIDriver final : public rex::ui::IUIDriver {
 public:
  std::string_view GetName() const override { return "recomparch-headless"; }
  rex::Result<void> Initialize(rex::IDriverContext&) override { return rex::Ok(); }
  void Shutdown() override {}

  // true: a title app refuses a UI driver without a display ("the app needs a window"); the
  // "window" opens as far as ReXGlue's UI system knows, but has no native window behind it
  bool HasDisplay() const override { return true; }
  rex::Result<void> OpenWindow(const rex::ui::WindowConfig& config) override {
    size_ = {config.width ? config.width : 1280, config.height ? config.height : 720};
    return rex::Ok();
  }
  void CloseUIWindow() override {}
  void SetTitle(std::string_view) override {}
  void SetSize(rex::u32 width, rex::u32 height) override { size_ = {width, height}; }
  void SetLimits(rex::u32, rex::u32, rex::ui::AspectRatio) override {}
  void SetFullscreen(bool, bool, rex::i32, rex::u32, rex::u32) override {}
  void RaiseWindow() override {}
  void SetCursorShape(bool, rex::ui::CursorShape) override {}
  void SetPointerMode(rex::PointerMode) override {}
  void CaptureMouse(bool) override {}
  rex::f32 GetContentScale() const override { return 1.0f; }
  rex::ui::WindowSize GetWindowSize() const override { return size_; }
  bool HasFocus() const override { return false; }
  void SetTextInputActive(bool) override {}
  // No native window: ReXGlue's graphics module then gives its driver no surface.
  rex::Result<rex::NativeWindow> GetNativeWindow() const override {
    return rex::Err<rex::NativeWindow>(rex::ErrorCategory::kNotFound, "recomparch-headless: no window");
  }
  bool WaitEvents(rex::ui::IUIEventListener&, rex::u32 timeout_ms) override {
    std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms < 50 ? timeout_ms : 50));
    return true;
  }
  void WakeUp() override {}
  // Never a dialog: the text goes to stderr (the program's log) and the first button is chosen.
  rex::Result<rex::u32> ShowMessageBox(rex::MessageType, std::string_view title, std::string_view body,
                                       std::span<const std::string>) override {
    std::fprintf(stderr, "message box (not shown): %.*s: %.*s\n", int(title.size()), title.data(),
                 int(body.size()), body.data());
    return 0u;
  }
  rex::Result<std::vector<std::filesystem::path>> ShowFileDialog(const rex::ui::FileDialogConfig&) override {
    return rex::Err<std::vector<std::filesystem::path>>(rex::ErrorCategory::kNotFound,
                                                        "recomparch-headless: no file dialog");
  }
  std::vector<rex::ui::Monitor> GetDisplays() override {
    rex::ui::Monitor m;
    m.name = "headless";
    m.width = 1280;
    m.height = 720;
    m.refresh_rate = 60;
    return {m};
  }
  // (ReXGlue 0.15 moved HostLocale from rex::ui to rex::platform)
  std::vector<rex::platform::HostLocale> GetPreferredLocales() override { return {}; }
  std::string GetClipboardText() override { return {}; }
  void SetClipboardText(std::string_view) override {}

 private:
  rex::ui::WindowSize size_{1280, 720};
};

// The module ReXGlue finds the driver in: named rexui-<driver>, as its own rexui-sdl3 is
class HeadlessUIModule final : public rex::Module, public rex::IDriverModule {
 public:
  REX_MODULE_NAME("rexui-recomparch-headless")
  REX_SERVES(rex::IDriverModule)

  std::span<const rex::DriverRegistration> GetDrivers() const override {
    static const rex::DriverRegistration kDrivers[] = {
        {rex::DriverType::kUI, "recomparch-headless", rex::GraphicsFamily::kNone,
         []() -> std::unique_ptr<rex::IDriver> { return std::make_unique<HeadlessUIDriver>(); }},
    };
    return kDrivers;
  }
};

inline HeadlessUIModule& RecompArchHeadlessUIModule() {
  static HeadlessUIModule module;
  return module;
}

}  // namespace recomparch
