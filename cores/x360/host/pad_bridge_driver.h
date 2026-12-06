// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// The Xbox 360 games' controllers from RecompArch's pad bridge (cores/bridge/
// recomparch_pad_bridge.h): a ReXGlue input driver named "recomparch", compiled into each
// game's program as a module of its own ("rexhid-recomparch"). RecompArch starts the program
// with --hid.drivers=recomparch while it bridges, so ReXGlue's input system reads these four
// controllers instead of its own SDL3 driver's; started any other way, the program keeps
// ReXGlue's drivers (the bridge's environment variable isn't there).
//
// The bridge also sends commands (its hotkeys, the hub's menu): Toggle Fullscreen is done here,
// on the UI thread, through ReXGlue's ui.fullscreen setting, when the game reads its pads.
//
// Use: return &RecompArchPadModule() from the title app's OnRegisterModules (templates/main.cpp.in).
#pragma once

#include <rex/driver_context.h>
#include <rex/driver_module.h>
#include <rex/hid/input_driver.h>
#include <rex/module.h>
#include <rex/result.h>
#include <rex/ui/ui_system.h>

#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "recomparch_pad_bridge.h"

namespace recomparch {

class PadBridgeDriver final : public rex::hid::IInputDriver {
 public:
  std::string_view GetName() const override { return "recomparch"; }

  rex::Result<void> Initialize(rex::IDriverContext&) override {
    if (!Attach())
      return rex::Err(rex::ErrorCategory::kNotFound,
                      "recomparch: no pad bridge (the program wasn't started by RecompArch)");
    return rex::Ok();
  }

  void Shutdown() override {
    // (motors off: the bridge passes it on)
    for (unsigned port = 0; port < RA_BRIDGE_PORTS; port++) ra_bridge_rumble(bridge_, port, 0, 0);
  }

  // Changes whenever the set of connected ports does
  rex::u64 GetDeviceRevision() const override {
    unsigned mask = ConnectedMask();
    if (mask != mask_) {
      mask_ = mask;
      revision_++;
    }
    return revision_;
  }

  void EnumerateDevices(std::vector<rex::hid::PadDevice>& out) override {
    out.clear();
    unsigned mask = ConnectedMask();
    for (unsigned port = 0; port < RA_BRIDGE_PORTS; port++) {
      if (!(mask & (1u << port))) continue;
      rex::hid::PadDevice d;
      d.id = rex::hid::PadDeviceID{port + 1};   // (0 is no pad)
      d.name = "RecompArch controller " + std::to_string(port + 1);
      d.info.type = rex::hid::PadType::kX360;
      out.push_back(std::move(d));
    }
    PollCommands();
  }

  rex::Result<rex::hid::PadState> GetDeviceState(rex::hid::PadDeviceID id) override {
    RaBridgePadState s;
    if (!Read(id, s)) return rex::Err<rex::hid::PadState>(rex::ErrorCategory::kNotFound, "recomparch: pad gone");
    PollCommands();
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
    RaBridgePadState s;
    if (!Read(id, s))
      return rex::Err<rex::hid::PadCapabilities>(rex::ErrorCategory::kNotFound, "recomparch: pad gone");
    // a standard wired Xbox 360 controller: every button and axis, both motors
    rex::hid::PadCapabilities c;
    c.subtype = 0x01;
    c.supported.buttons = 0xF7FF;   // every PadButton bit
    c.supported.left_trigger = c.supported.right_trigger = 0xFF;
    c.supported.thumb_lx = c.supported.thumb_ly = c.supported.thumb_rx = c.supported.thumb_ry = -64;   // (0xFFC0: full resolution)
    c.motors.left_motor = c.motors.right_motor = 0xFFFF;
    return c;
  }

  rex::Result<void> SetDeviceVibration(rex::hid::PadDeviceID id, const rex::hid::PadVibration& v) override {
    if (id.value < 1 || id.value > RA_BRIDGE_PORTS)
      return rex::Err(rex::ErrorCategory::kNotFound, "recomparch: no such pad");
    ra_bridge_rumble(bridge_, (unsigned)id.value - 1, v.left_motor, v.right_motor);
    return rex::Ok();
  }

 // Finds the bridge's block (Initialize; the core's self-test calls it directly)
  bool Attach() {
    bridge_ = ra_bridge_open();
    return bridge_ != nullptr;
  }

 private:
  bool Read(rex::hid::PadDeviceID id, RaBridgePadState& s) const {
    return id.value >= 1 && id.value <= RA_BRIDGE_PORTS && ra_bridge_read(bridge_, (unsigned)id.value - 1, &s);
  }

  unsigned ConnectedMask() const {
    unsigned mask = 0;
    RaBridgePadState s;
    for (unsigned port = 0; port < RA_BRIDGE_PORTS; port++)
      if (ra_bridge_read(bridge_, port, &s)) mask |= 1u << port;
    return mask;
  }

  // The bridge's commands: Toggle Fullscreen through ReXGlue's setting, on the UI thread
  void PollCommands() {
    uint32_t cmd = ra_bridge_take_command(bridge_);
    if (cmd != RA_CMD_FULLSCREEN) return;
    if (auto* ui = REX_INTERFACE(rex::ui::IUISystem)) {
      ui->PostTask([ui] {
        auto& fullscreen = ui->GetSettings().fullscreen;
        (void)fullscreen.Set(!fullscreen.Get());
      });
    }
  }

  RaBridge* bridge_ = nullptr;
  mutable unsigned mask_ = 0;
  mutable rex::u64 revision_ = 1;
};

// The module ReXGlue finds the driver in: named rexhid-<driver>, as its own driver modules
// (rexhid-sdl3, rexhid-xinput) are
class PadBridgeModule final : public rex::IModule, public rex::IDriverModule {
 public:
  REX_MODULE_SERVES(rex::IDriverModule)

  std::string_view GetName() const override { return "rexhid-recomparch"; }
  rex::Result<void> Connect(rex::IInterfaceFactory&) override { return rex::Ok(); }
  void Disconnect() override {}
  rex::Result<void> Init() override { return rex::Ok(); }
  void Shutdown() override {}
  rex::IInterface* QueryInterface(std::string_view name, rex::u32 version) override {
    return rex::FindModuleInterface<rex::IDriverModule>(*this, name, version);
  }

  std::span<const rex::DriverRegistration> GetDrivers() const override {
    static const rex::DriverRegistration kDrivers[] = {
        {rex::DriverType::kInput, "recomparch", rex::GraphicsFamily::kNone,
         []() -> std::unique_ptr<rex::IDriver> { return std::make_unique<PadBridgeDriver>(); }},
    };
    return kDrivers;
  }
};

inline PadBridgeModule& RecompArchPadModule() {
  static PadBridgeModule module;
  return module;
}

}  // namespace recomparch
