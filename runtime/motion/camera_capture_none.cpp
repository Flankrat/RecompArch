// SPDX-License-Identifier: GPL-3.0-or-later
// No camera support on this platform (camera_capture.h). RecompArch's own code.
#include "motion/camera_capture.h"
#include "motion/camera_gate.h"

namespace motion
{
std::vector<std::string> CameraCapture::Devices()
{
    CameraGate::Note(CameraStep::list_devices);
    return {};
}

std::unique_ptr<CameraCapture> CameraCapture::Open(uint32_t, uint32_t, const std::string&, std::string& why)
{
    CameraGate::Note(CameraStep::open_device);
    why = "this platform has no camera support";
    return nullptr;
}
}  // namespace motion
