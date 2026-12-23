// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): only
// the names the rest of PPSSPP mentions, and nothing behind them.
#pragma once
class PointerWrap;
inline void __UsbCamInit() {}
inline void __UsbCamShutdown() {}
inline void __UsbCamDoState(PointerWrap &) {}
inline void Register_sceUsbCam() {}
namespace Camera { inline void onCameraDeviceChange() {} }
