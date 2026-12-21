// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/kinect_sensor_freenect.cpp, class FreenectKinect and
// open_freenect, commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free
// Riders Recompiled contributors, licensed GPL-3.0-or-later.
// https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 13): Windows and Linux instead of macOS; only the
// cameras (no motor, LED or microphones: camera subdevice only); the pose and the player cut
// moved to the program (sensor_kinect.cpp), so this hands over the pictures through
// kinect_driver.h; RECOMP_KINECT_MIRROR instead of SFR_FREENECT_MIRROR.
//
// A Kinect for Xbox 360 (or Kinect for Windows v1) through libfreenect (Apache-2.0): depth in
// millimetres at 640x480 (FREENECT_DEPTH_MM, the depth camera's own view) halved to the game's
// 320x240, and the RGB camera at 640x480. libfreenect's
// event thread copies each picture and goes; next() hands the newest of each over.
#include "driver.h"

#include <libfreenect.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/time.h>
#endif

namespace rk
{
namespace
{
constexpr uint32_t kW = 640, kH = 480, kDW = 320, kDH = 240;

class FreenectV1 final : public Sensor
{
public:
    FreenectV1(freenect_context* context, freenect_device* device) : m_context(context), m_device(device)
    {
        freenect_set_user(m_device, this);
        freenect_set_depth_callback(m_device, [](freenect_device* d, void* data, uint32_t) {
            static_cast<FreenectV1*>(freenect_get_user(d))->OnDepth(static_cast<const uint16_t*>(data));
        });
        freenect_set_video_callback(m_device, [](freenect_device* d, void* data, uint32_t) {
            static_cast<FreenectV1*>(freenect_get_user(d))->OnColour(static_cast<const uint8_t*>(data));
        });
    }

    bool Start()
    {
        if (freenect_start_depth(m_device) < 0 || freenect_start_video(m_device) < 0) return false;
        m_events = std::thread([this] {
            while (!m_stopping)
            {
                timeval wait{0, 100000};
                if (freenect_process_events_timeout(m_context, &wait) < 0)
                {
                    Log("v1: libfreenect's events failed (unplugged?)");
                    m_failed = true;
                    m_arrived.notify_all();
                    break;
                }
            }
        });
        Log("v1 started (libfreenect, depth 640x480 mm -> 320x240, colour 640x480, mirrored %d)", MirrorPictures() ? 1 : 0);
        return true;
    }

    ~FreenectV1() override
    {
        m_stopping = true;
        m_arrived.notify_all();
        if (m_events.joinable()) m_events.join();
        freenect_stop_depth(m_device);
        freenect_stop_video(m_device);
        freenect_close_device(m_device);
        freenect_shutdown(m_context);
        Log("v1 stopped");
    }

    int Next(uint32_t timeoutMs, RkFrame& out) override
    {
        std::unique_lock lock(m_lock);
        const bool any = m_arrived.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
            return m_failed || m_depthArrived != m_depthGiven || m_colourArrived != m_colourGiven;
        });
        if (m_failed) return -1;
        if (!any) return 0;
        if (m_depthArrived != m_depthGiven) m_depthOut = m_depthNew, m_depthGiven = m_depthArrived;
        if (m_colourArrived != m_colourGiven) m_colourOut = m_colourNew, m_colourGiven = m_colourArrived;
        const uint32_t size = out.struct_size;
        std::memset(&out, 0, sizeof(RkFrame));
        out.struct_size = size;
        out.model = RK_MODEL_V1;
        out.depth_number = m_depthOut.empty() ? 0 : m_depthGiven;
        out.depth_width = kDW, out.depth_height = kDH;
        out.depth_mm = m_depthOut.empty() ? nullptr : m_depthOut.data();
        out.focal_x = out.focal_y = 285.63f;   // the nominal lens at 320x240 (NuiImageCamera.h)
        out.centre_x = 160.0f, out.centre_y = 120.0f;
        out.colour_number = m_colourOut.empty() ? 0 : m_colourGiven;
        out.colour_width = kW, out.colour_height = kH;
        out.colour_bgra = m_colourOut.empty() ? nullptr : m_colourOut.data();
        return 1;
    }

private:
    // libfreenect's thread: copy and go
    void OnDepth(const uint16_t* depth)
    {
        std::lock_guard g(m_lock);
        const bool flip = MirrorPictures();
        m_depthNew.assign(size_t(kDW) * kDH, 0);
        for (uint32_t y = 0; y < kDH; ++y)
            for (uint32_t x = 0; x < kDW; ++x)
            {
                uint16_t nearest = 0;   // the nearest measured depth of each 2x2 (FRR's kinect_depth_halve)
                for (uint32_t dy = 0; dy < 2; ++dy)
                    for (uint32_t dx = 0; dx < 2; ++dx)
                    {
                        const uint32_t sx = flip ? kW - 1 - (2 * x + dx) : 2 * x + dx;
                        const uint16_t mm = depth[size_t(2 * y + dy) * kW + sx];
                        if (mm && (!nearest || mm < nearest)) nearest = mm;
                    }
                m_depthNew[size_t(y) * kDW + x] = nearest;
            }
        ++m_depthArrived;
        m_arrived.notify_one();
    }

    void OnColour(const uint8_t* rgb)
    {
        std::lock_guard g(m_lock);
        const bool flip = MirrorPictures();
        m_colourNew.resize(size_t(kW) * kH * 4);
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x)
            {
                const uint8_t* in = rgb + (size_t(y) * kW + (flip ? kW - 1 - x : x)) * 3;
                uint8_t* o = &m_colourNew[(size_t(y) * kW + x) * 4];
                o[0] = in[2], o[1] = in[1], o[2] = in[0], o[3] = 255;
            }
        ++m_colourArrived;
        m_arrived.notify_one();
    }

    freenect_context* m_context;
    freenect_device* m_device;
    std::atomic<bool> m_stopping{false};
    std::thread m_events;
    std::mutex m_lock;
    std::condition_variable m_arrived;
    bool m_failed = false;
    std::vector<uint16_t> m_depthNew, m_depthOut;
    std::vector<uint8_t> m_colourNew, m_colourOut;
    uint64_t m_depthArrived = 0, m_colourArrived = 0, m_depthGiven = 0, m_colourGiven = 0;
};
}  // namespace

std::unique_ptr<Sensor> OpenV1(std::string& why)
{
    freenect_context* context = nullptr;
    if (freenect_init(&context, nullptr) < 0 || !context)
    {
        why = "no-usb (libusb could not start)";
        return nullptr;
    }
    freenect_set_log_level(context, FREENECT_LOG_WARNING);
    // the cameras only: no motor, LED, accelerometer or microphones
    freenect_select_subdevices(context, FREENECT_DEVICE_CAMERA);
    if (freenect_num_devices(context) < 1)
    {
        freenect_shutdown(context);
        why = "no-sensor (no Kinect for Xbox 360 found; on Windows it needs the WinUSB driver: docs/kinect.md)";
        return nullptr;
    }
    freenect_device* device = nullptr;
    if (freenect_open_device(context, &device, 0) < 0 || !device)
    {
        freenect_shutdown(context);
        why = "start-failed (the Kinect would not open: another program may hold it, or its driver is not WinUSB)";
        return nullptr;
    }
    const freenect_frame_mode depthMode = freenect_find_depth_mode(FREENECT_RESOLUTION_MEDIUM, FREENECT_DEPTH_MM);
    const freenect_frame_mode colourMode = freenect_find_video_mode(FREENECT_RESOLUTION_MEDIUM, FREENECT_VIDEO_RGB);
    if (!depthMode.is_valid || !colourMode.is_valid || freenect_set_depth_mode(device, depthMode) < 0 ||
        freenect_set_video_mode(device, colourMode) < 0)
    {
        freenect_close_device(device);
        freenect_shutdown(context);
        why = "start-failed (the camera modes were refused)";
        return nullptr;
    }
    auto sensor = std::make_unique<FreenectV1>(context, device);
    if (!sensor->Start())
    {
        why = "start-failed (the cameras would not start)";
        return nullptr;   // (the destructor lets the device go)
    }
    return sensor;
}
}  // namespace rk
