// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// From Dolphin (Source/Core/Core/IOS/USB/LibusbDevice.h), ported to RecompArch's IOS
// through usb_compat.h; kept close to Dolphin's.

#pragma once

#if defined(__LIBUSB__)
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "usb_compat.h"
#include "usb_common.h"
#include "libusb_utils.h"

struct libusb_device;
struct libusb_device_descriptor;
struct libusb_device_handle;
struct libusb_transfer;

namespace IOS::HLE::USB
{
class LibusbDevice final : public Device
{
public:
  LibusbDevice(libusb_device* device, const libusb_device_descriptor& device_descriptor);
  ~LibusbDevice() override;
  DeviceDescriptor GetDeviceDescriptor() const override;
  std::vector<ConfigDescriptor> GetConfigurations() const override;
  std::vector<InterfaceDescriptor> GetInterfaces(u8 config) const override;
  std::vector<EndpointDescriptor> GetEndpoints(u8 config, u8 iface, u8 alt) const override;
  std::string GetErrorName(int error_code) const override;
  bool Attach() override;
  bool AttachAndChangeInterface(u8 iface) override;
  int CancelTransfer(u8 endpoint) override;
  int ChangeInterface(u8 iface) override;
  int GetNumberOfAltSettings(u8 iface) override;
  int SetAltSetting(u8 alt_setting) override;
  int SubmitTransfer(std::unique_ptr<CtrlMessage> message) override;
  int SubmitTransfer(std::unique_ptr<BulkMessage> message) override;
  int SubmitTransfer(std::unique_ptr<IntrMessage> message) override;
  int SubmitTransfer(std::unique_ptr<IsoMessage> message) override;

  // (RecompArch: the interfaces whose driver was taken off go back to the system, on every open device; as the program ends)
  static void GiveAllBack();

private:
  std::vector<LibusbUtils::ConfigDescriptor> m_config_descriptors;
  u16 m_vid = 0;
  u16 m_pid = 0;
  u16 m_spoofed_vid = 0;
  u16 m_spoofed_pid = 0;
  u8 m_active_interface = 0;
  bool m_device_attached = false;
  bool m_needs_playstation_rock_band_3_instrument_control_transfer = false;

  libusb_device* m_device = nullptr;
  libusb_device_handle* m_handle = nullptr;

  class TransferEndpoint final
  {
  public:
    void AddTransfer(std::unique_ptr<TransferCommand> command, libusb_transfer* transfer);
    void HandleTransfer(libusb_transfer* tr,
                        const std::function<s32(const TransferCommand&)>& function);
    void CancelTransfers();

  private:
    std::mutex m_transfers_mutex;
    std::map<libusb_transfer*, std::unique_ptr<TransferCommand>> m_transfers;
  };
  std::map<u8, TransferEndpoint> m_transfer_endpoints;
  static void CtrlTransferCallback(libusb_transfer* transfer);
  static void TransferCallback(libusb_transfer* transfer);

  void DisguisePlayStationDevice();
  int SubmitPlayStationRockBand3InstrumentControlTransfer();

  int ClaimAllInterfaces(u8 config_num);
  // (RecompArch: Dolphin leaves the system's driver off until the device is plugged in again)
  void GiveBack();
  std::atomic<u32> m_driver_taken_off = 0;  // a bit for each interface
  int ReleaseAllInterfaces(u8 config_num) const;
  int ReleaseAllInterfacesForCurrentConfig() const;
};
}  // namespace IOS::HLE::USB
#endif
