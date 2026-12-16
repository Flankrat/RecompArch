// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// From Dolphin (https://github.com/dolphin-emu/dolphin) at commit 44f6a70, GPL-2.0-or-later:
// Source/Core/Core/IOS/STM/STM.h and STM.cpp in one file (/dev/stm/immediate and
// /dev/stm/eventhook).
// RecompArch changes:
// - IDLE and SHUTDOWN end the program (IOS_LeaveGame) instead of stopping emulation;
// - both hot-reset ioctls (HOTRESET and HOTRESET_FOR_PD) restart the program (IOS_HotReset);
//   Dolphin only logs HOTRESET and calls HOTRESET_FOR_PD unimplemented;
// - log lines worded afresh; save states left out;
// - the devices live in this file, not in a kernel object, so an IOS reload calls
//   ResetSTMDevices to do what destroying Dolphin's kernel does (the pending hook is dropped);
// - at the end, the functions RecompArch's framework makes the devices with.
#include "device.h"

#include <memory>

namespace IOS::HLE
{
enum
{
  // /dev/stm/eventhook
  IOCTL_STM_EVENTHOOK = 0x1000,

  // /dev/stm/immediate
  IOCTL_STM_HOTRESET = 0x2001,
  IOCTL_STM_HOTRESET_FOR_PD = 0x2002,
  IOCTL_STM_SHUTDOWN = 0x2003,
  IOCTL_STM_IDLE = 0x2004,
  IOCTL_STM_WAKEUP = 0x2005,
  IOCTL_STM_GET_IDLEMODE = 0x3001,
  IOCTL_STM_RELEASE_EH = 0x3002,
  IOCTL_STM_READDDRREG = 0x4001,
  IOCTL_STM_READDDRREG2 = 0x4002,
  IOCTL_STM_VIDIMMING = 0x5001,
  IOCTL_STM_LEDFLASH = 0x6001,
  IOCTL_STM_LEDMODE = 0x6002,
  IOCTL_STM_READVER = 0x7001,
  IOCTL_STM_WRITEDMCU = 0x8001,
};

enum
{
  STM_EVENT_RESET = 0x00020000,
  STM_EVENT_POWER = 0x00000800
};


// The /dev/stm/immediate
class STMImmediateDevice final : public EmulationDevice
{
public:
  using EmulationDevice::EmulationDevice;
  std::optional<IPCReply> IOCtl(const IOCtlRequest& request) override;
};

// The /dev/stm/eventhook
class STMEventHookDevice final : public EmulationDevice
{
public:
  using EmulationDevice::EmulationDevice;
  ~STMEventHookDevice() override;
  std::optional<IPCReply> IOCtl(const IOCtlRequest& request) override;

  bool HasHookInstalled() const;
  void ResetButton() const;
  void PowerButton() const;

private:
  void TriggerEvent(u32 event) const;
};

static std::unique_ptr<IOCtlRequest> s_event_hook_request;

std::optional<IPCReply> STMImmediateDevice::IOCtl(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  s32 return_value = IPC_SUCCESS;
  switch (request.request)
  {
  case IOCTL_STM_IDLE:
  case IOCTL_STM_SHUTDOWN:
    // (RecompArch: the game asked to power off; the program ends here)
    IOS_LeaveGame("power off");

  case IOCTL_STM_RELEASE_EH:
    if (!s_event_hook_request)
    {
      return_value = IPC_ENOENT;
      break;
    }
    memory.Write_U32(0, s_event_hook_request->buffer_out);
    GetEmulationKernel().EnqueueIPCReply(*s_event_hook_request, IPC_SUCCESS);
    s_event_hook_request.reset();
    break;

  case IOCTL_STM_HOTRESET:
  case IOCTL_STM_HOTRESET_FOR_PD:
    // (RecompArch: the game asked for a reset; the program starts the game again)
    IOS_HotReset();

  case IOCTL_STM_VIDIMMING:  // (Input: 20 bytes, Output: 20 bytes)
    INFO_LOG_FMT(IOS_STM, "{}: screen dimming request (ignored)", GetDeviceName());
    // memory.Write_U32(1, buffer_out);
    // return_value = 1;
    break;

  case IOCTL_STM_LEDMODE:  // (Input: 20 bytes, Output: 20 bytes)
    INFO_LOG_FMT(IOS_STM, "{}: LED mode request (ignored)", GetDeviceName());
    break;

  case IOCTL_STM_WAKEUP:
  case IOCTL_STM_GET_IDLEMODE:
  case IOCTL_STM_READDDRREG:
  case IOCTL_STM_READDDRREG2:
  case IOCTL_STM_LEDFLASH:
  case IOCTL_STM_READVER:
  case IOCTL_STM_WRITEDMCU:
    WARN_LOG_FMT(IOS_STM, "{}: ioctl {:#x} is not handled (answered with success)", GetDeviceName(),
                 request.request);
    break;

  default:
    request.DumpUnknown(GetSystem(), GetDeviceName(), Common::Log::LogType::IOS_STM);
    return_value = IPC_UNKNOWN;
    break;
  }

  return IPCReply(return_value);
}

STMEventHookDevice::~STMEventHookDevice()
{
  s_event_hook_request.reset();
}

std::optional<IPCReply> STMEventHookDevice::IOCtl(const IOCtlRequest& request)
{
  if (request.request != IOCTL_STM_EVENTHOOK)
    return IPCReply(IPC_UNKNOWN);

  if (s_event_hook_request)
    return IPCReply(IPC_EEXIST);

  // IOCTL_STM_EVENTHOOK waits until the reset button or power button is pressed.
  s_event_hook_request = std::make_unique<IOCtlRequest>(GetSystem(), request.address);
  return std::nullopt;
}

bool STMEventHookDevice::HasHookInstalled() const
{
  return s_event_hook_request != nullptr;
}

void STMEventHookDevice::TriggerEvent(const u32 event) const
{
  // If the device isn't open, ignore the button press.
  if (!m_is_active || !s_event_hook_request)
    return;

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  memory.Write_U32(event, s_event_hook_request->buffer_out);
  GetEmulationKernel().EnqueueIPCReply(*s_event_hook_request, IPC_SUCCESS);
  s_event_hook_request.reset();
}

void STMEventHookDevice::ResetButton() const
{
  // The reset button triggers STM_EVENT_RESET.
  TriggerEvent(STM_EVENT_RESET);
}

void STMEventHookDevice::PowerButton() const
{
  TriggerEvent(STM_EVENT_POWER);
}

namespace
{
std::shared_ptr<STMImmediateDevice> s_immediate;
std::shared_ptr<STMEventHookDevice> s_eventhook;
}  // namespace

// (RecompArch) an IOS reload: Dolphin's new kernel destroys the old devices, and the event hook's
// destructor drops the pending hook request without answering it (the game may reuse that
// memory). The next open makes new devices, so the next registration is pending again.
void ResetSTMDevices()
{
  s_event_hook_request.reset();
  s_immediate.reset();
  s_eventhook.reset();
}
}  // namespace IOS::HLE

std::shared_ptr<IOSDevice> MakeSTMImmediate()
{
  using namespace IOS::HLE;
  if (!s_immediate)
    s_immediate = std::make_shared<STMImmediateDevice>(EmulationKernel::Get(), "/dev/stm/immediate");
  return std::make_shared<HleDeviceFile>(s_immediate, "/dev/stm/immediate");
}

std::shared_ptr<IOSDevice> MakeSTMEventHook()
{
  using namespace IOS::HLE;
  if (!s_eventhook)
    s_eventhook = std::make_shared<STMEventHookDevice>(EmulationKernel::Get(), "/dev/stm/eventhook");
  return std::make_shared<HleDeviceFile>(s_eventhook, "/dev/stm/eventhook");
}
