// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// From Dolphin (Source/Core/Core/IOS/USB/USB_VEN/VEN.h), ported to RecompArch's IOS
// through usb_compat.h; kept close to Dolphin's.

#pragma once

#include "usb_compat.h"
#include "usb_host.h"
#include "usbv5.h"

namespace IOS::HLE
{
class USB_VEN final : public USBV5ResourceManager
{
public:
  using USBV5ResourceManager::USBV5ResourceManager;
  ~USB_VEN() override;

  std::optional<IPCReply> IOCtl(const IOCtlRequest& request) override;
  std::optional<IPCReply> IOCtlV(const IOCtlVRequest& request) override;

private:
  IPCReply CancelEndpoint(USBV5Device& device, const IOCtlRequest& request);
  IPCReply GetDeviceInfo(USBV5Device& device, const IOCtlRequest& request);

  s32 SubmitTransfer(USB::Device& device, const IOCtlVRequest& ioctlv);
  bool HasInterfaceNumberInIDs() const override { return false; }
};
}  // namespace IOS::HLE
