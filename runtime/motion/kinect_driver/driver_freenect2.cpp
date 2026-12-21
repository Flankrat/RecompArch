// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/kinect_sensor_freenect2.cpp, class FreenectKinectV2,
// depth_camera and open_freenect2, commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee
// and the Free Riders Recompiled contributors, licensed GPL-3.0-or-later.
// https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 13): Windows and Linux instead of macOS (libfreenect2's
// CPU depth pipeline; colour decoded by stb_image behind libfreenect2's TurboJPEG interface,
// turbojpeg_stb.cpp, instead of VideoToolbox); the pose, the player cut and the virtual v1 moved
// to the program (sensor_kinect.cpp), so this hands over the pictures through kinect_driver.h; a
// mirrored picture's colour map is turned round here too; RECOMP_KINECT_MIRROR.
//
// A Kinect for Xbox One (or Kinect for Windows v2, with its adapter) through libfreenect2
// (Apache-2.0): each pair of pictures, the depth through libfreenect2's registration (its lens
// with the distortion taken out, and for each depth pixel the colour pixel it falls on), the
// colour at half size for the pose model.
#include "driver.h"

#include <libfreenect2/frame_listener_impl.h>
#include <libfreenect2/libfreenect2.hpp>
#include <libfreenect2/logger.h>
#include <libfreenect2/packet_pipeline.h>
#include <libfreenect2/registration.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace rk
{
namespace
{
constexpr uint32_t kColourW = 1920, kColourH = 1080, kPoseW = kColourW / 2, kPoseH = kColourH / 2;
constexpr uint32_t kDepthW = 512, kDepthH = 424;

class FreenectV2 final : public Sensor
{
public:
    FreenectV2(std::unique_ptr<libfreenect2::Freenect2> freenect, libfreenect2::Freenect2Device* device)
        : m_freenect(std::move(freenect)), m_device(device),
          m_listener(libfreenect2::Frame::Color | libfreenect2::Frame::Depth),
          m_undistorted(kDepthW, kDepthH, 4), m_registered(kDepthW, kDepthH, 4)
    {
        m_device->setColorFrameListener(&m_listener);
        m_device->setIrAndDepthFrameListener(&m_listener);
    }

    bool Start()
    {
        if (!m_device->start()) return false;
        m_started = true;
        m_ir = m_device->getIrCameraParams();
        m_registration = std::make_unique<libfreenect2::Registration>(m_ir, m_device->getColorCameraParams());
        m_colourOfDepthRaw.assign(size_t(kDepthW) * kDepthH, -1);
        Log("v2 started (libfreenect2, CPU depth, firmware %s, lens %.1f %.1f %.1f %.1f, mirrored %d)",
            m_device->getFirmwareVersion().c_str(), m_ir.fx, m_ir.fy, m_ir.cx, m_ir.cy, MirrorPictures() ? 1 : 0);
        return true;
    }

    ~FreenectV2() override
    {
        if (m_started) m_device->stop();
        m_device->close();
        Log("v2 stopped");
        // m_freenect closes after the device it opened
    }

    int Next(uint32_t timeoutMs, RkFrame& out) override
    {
        libfreenect2::FrameMap frames;
        if (!m_listener.waitForNewFrame(frames, int(timeoutMs))) return 0;
        const libfreenect2::Frame* rgb = frames[libfreenect2::Frame::Color];
        const libfreenect2::Frame* depth = frames[libfreenect2::Frame::Depth];
        const bool usable = rgb && depth && rgb->width == kColourW && rgb->height == kColourH && rgb->bytes_per_pixel == 4 &&
                            depth->width == kDepthW && depth->height == kDepthH;
        if (usable)
        {
            m_registration->apply(rgb, depth, &m_undistorted, &m_registered, true, nullptr, m_colourOfDepthRaw.data());
            Pictures(*rgb);
        }
        m_listener.release(frames);
        if (!usable) return 0;
        ++m_number;
        const bool flip = MirrorPictures();
        const uint32_t size = out.struct_size;
        std::memset(&out, 0, sizeof(RkFrame));
        out.struct_size = size;
        out.model = RK_MODEL_V2;
        out.depth_number = out.colour_number = m_number;
        out.depth_width = kDepthW, out.depth_height = kDepthH;
        out.depth_mm = m_depth.data();
        // registration's lens, pixel centres where getPointXYZ puts them ((c + 0.5 - cx) / fx),
        // turned round with the pictures (FRR's depth_camera)
        out.focal_x = m_ir.fx, out.focal_y = m_ir.fy;
        out.centre_x = flip ? float(kDepthW) - 0.5f - m_ir.cx : m_ir.cx - 0.5f;
        out.centre_y = m_ir.cy - 0.5f;
        out.colour_width = kPoseW, out.colour_height = kPoseH;
        out.colour_bgra = m_pose.data();
        out.colour_of_depth = m_colourOfDepth.data();
        out.colour_full_width = kColourW, out.colour_full_height = kColourH;
        return 1;
    }

private:
    // The newest pair as the program wants them: whole millimetres, the colour at half size (each
    // 2x2's mean), the colour map; all turned round when the pictures are.
    void Pictures(const libfreenect2::Frame& rgb)
    {
        const bool flip = MirrorPictures();
        const auto* mm = reinterpret_cast<const float*>(m_undistorted.data);
        m_depth.resize(size_t(kDepthW) * kDepthH);
        m_colourOfDepth.resize(m_depth.size());
        for (uint32_t y = 0; y < kDepthH; ++y)
            for (uint32_t x = 0; x < kDepthW; ++x)
            {
                const size_t from = size_t(y) * kDepthW + (flip ? kDepthW - 1 - x : x), to = size_t(y) * kDepthW + x;
                const float v = mm[from];
                m_depth[to] = std::isfinite(v) && v > 0 ? uint16_t((std::min)(v + 0.5f, 65535.0f)) : 0;
                int32_t c = m_colourOfDepthRaw[from];
                if (flip && c >= 0) c = int32_t((c / int32_t(kColourW)) * int32_t(kColourW) + (int32_t(kColourW) - 1 - c % int32_t(kColourW)));
                m_colourOfDepth[to] = c;
            }
        m_pose.resize(size_t(kPoseW) * kPoseH * 4);
        for (uint32_t y = 0; y < kPoseH; ++y)
            for (uint32_t x = 0; x < kPoseW; ++x)
            {
                const uint32_t fromX = flip ? kColourW - 2 - 2 * x : 2 * x;
                const uint8_t* a = rgb.data + (size_t(2 * y) * kColourW + fromX) * 4;
                const uint8_t* b = a + size_t(kColourW) * 4;
                uint8_t* to = &m_pose[(size_t(y) * kPoseW + x) * 4];
                for (int c = 0; c < 3; ++c) to[c] = uint8_t((a[c] + a[4 + c] + b[c] + b[4 + c] + 2) / 4);
                to[3] = 255;
            }
    }

    std::unique_ptr<libfreenect2::Freenect2> m_freenect;
    libfreenect2::Freenect2Device* m_device;
    libfreenect2::SyncMultiFrameListener m_listener;
    libfreenect2::Frame m_undistorted, m_registered;
    std::unique_ptr<libfreenect2::Registration> m_registration;
    libfreenect2::Freenect2Device::IrCameraParams m_ir{};
    bool m_started = false;
    uint64_t m_number = 0;
    std::vector<int> m_colourOfDepthRaw;
    std::vector<int32_t> m_colourOfDepth;
    std::vector<uint16_t> m_depth;
    std::vector<uint8_t> m_pose;
};
}  // namespace

std::unique_ptr<Sensor> OpenV2(std::string& why)
{
    libfreenect2::setGlobalLogger(libfreenect2::createConsoleLogger(libfreenect2::Logger::Warning));
    auto freenect = std::make_unique<libfreenect2::Freenect2>();
    if (freenect->enumerateDevices() < 1)
    {
        why = "no-sensor (no Kinect for Xbox One found; it needs its adapter, USB 3, and on Windows the WinUSB driver: docs/kinect.md)";
        return nullptr;
    }
    // the CPU pipeline (no OpenGL / OpenCL / CUDA); the device takes it and deletes it
    libfreenect2::Freenect2Device* device =
        freenect->openDevice(freenect->getDefaultDeviceSerialNumber(), new libfreenect2::CpuPacketPipeline());
    if (!device)
    {
        why = "start-failed (the Kinect would not open: another program may hold it, or its driver is not WinUSB)";
        return nullptr;
    }
    auto sensor = std::make_unique<FreenectV2>(std::move(freenect), device);
    if (!sensor->Start())
    {
        why = "start-failed (the cameras would not start)";
        return nullptr;
    }
    return sensor;
}
}  // namespace rk
