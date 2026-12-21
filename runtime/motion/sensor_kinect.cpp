// SPDX-License-Identifier: GPL-3.0-or-later
// A real Kinect as a body source (sensor_kinect.h). The Tracker's steps follow Free Riders
// Recompiled (src/kinect_sensor_freenect.cpp and src/kinect_sensor_freenect2.cpp, commit
// e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later; the library loading and the worker are RecompArch's.
#include "motion/sensor_kinect.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace motion
{
uint64_t SensorNowUs()
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

uint32_t KinectModelForSetting(const std::string& value)
{
    return value == "kinect1" ? RK_MODEL_V1 : value == "kinect2" ? RK_MODEL_V2 : 0;
}

namespace sensor
{
namespace
{
constexpr uint64_t kBodyLeavesUs = 500000;   // a body not seen for half a second has left (FRR)
}

void Tracker::Step(const RkFrame& f, PoseEstimator* estimator, uint64_t nowUs)
{
    const bool v2 = m_model == RK_MODEL_V2;
    const bool newDepth = f.depth_mm && f.depth_number && f.depth_number != m_depthSeen;
    const bool newColour = f.colour_bgra && f.colour_number && f.colour_number != m_colourSeen;
    if (newDepth)
    {
        m_depthSeen = f.depth_number;
        m_camera.width = f.depth_width, m_camera.height = f.depth_height;
        if (f.focal_x > 0 && f.focal_y > 0)
            m_camera.focal_x = f.focal_x, m_camera.focal_y = f.focal_y, m_camera.centre_x = f.centre_x, m_camera.centre_y = f.centre_y;
        m_depth.assign(f.depth_mm, f.depth_mm + m_camera.pixels());
        if (v2)
        {
            // where each colour pixel falls in the depth picture (4x4-pixel cells of the full picture)
            m_grid.build(f.colour_of_depth, m_depth, m_camera, f.colour_full_width, f.colour_full_height, 4, false);
            m_view.origin = {};
            m_view.z_scale = v2_fit_scale(m_camera.focal_y);
        }
    }
    if (newColour)
    {
        m_colourSeen = f.colour_number;
        m_colour.width = f.colour_width, m_colour.height = f.colour_height;
        m_colour.bgra.assign(f.colour_bgra, f.colour_bgra + size_t(f.colour_width) * f.colour_height * 4);
        m_colour.number = f.colour_number;
        // The pose, placed by the newest depth
        if (estimator && !m_depth.empty())
        {
            PoseLandmarks landmarks{};
            bool found = false;
            m_poses++;
            if (estimator->Estimate(m_colour, landmarks))
            {
                DepthBodySettings settings;
                if (v2)
                {
                    // the pose ran on the colour picture at half size; the grid is the full one's
                    const float up = f.colour_width ? float(f.colour_full_width) / float(f.colour_width) : 2.0f;
                    const auto toDepth = [&](float x, float y, float& dx, float& dy) { return m_grid.find(x * up, y * up, dx, dy); };
                    settings.places = JointPlaces::v2;
                    found = depth_body(landmarks, m_depth, m_camera, toDepth, settings, m_joints, m_states);
                }
                else found = depth_body_v1(landmarks, m_depth, settings, m_joints, m_states);
            }
            if (found)
            {
                if (!m_haveBody) m_trackingId = m_nextId++;
                m_haveBody = true;
                m_bodyAt = nowUs;
            }
        }
    }
    if (m_haveBody && nowUs - m_bodyAt > kBodyLeavesUs) m_haveBody = false;
    if (newColour || newDepth) PublishBody(nowUs);
    if (newDepth)
    {
        // the player's pixels (player 1: the one body the pose model finds), then the game's picture
        m_index.assign(m_depth.size(), 0);
        m_cut = m_haveBody ? cut_player(m_depth, m_camera, m_joints, 1, {}, m_index) : 0;
        if (v2)
        {
            m_bodyIndex.assign(m_depth.size(), kNoBody);
            for (size_t i = 0; i < m_index.size(); ++i)
                if (m_index[i]) m_bodyIndex[i] = 0;
            depth_camera_points(m_depth, m_camera, m_points);
            v2_synthesize_depth(m_points.data(), m_bodyIndex.data(), m_depth.size(), m_view, m_depthOut);
        }
        else depth_and_player(m_depth, m_index, m_depthOut);
        m_depthCount++;
    }
}

void Tracker::PublishBody(uint64_t nowUs)
{
    m_bodies.clear();
    m_bodyUs = nowUs;
    if (!m_haveBody) return;
    Body b;
    b.tracking_id = m_trackingId;
    for (uint32_t j = 0; j < kJoints; j++)
    {
        // a Kinect v2's skeleton goes into the same virtual v1 as its depth, so the two agree
        const Point p = m_model == RK_MODEL_V2 ? view_point(m_view, m_joints[j]) : m_joints[j];
        b.joints[j] = {p[0], p[1], p[2]};
        b.states[j] = m_states[j] > RA_NUI_TRACKED ? RA_NUI_TRACKED : m_states[j];
    }
    b.position = b.joints[joint::hip_center];
    m_bodies.push_back(b);
}
}  // namespace sensor

// ---------------------------------------------------------------- the driver library
namespace
{
std::mutex s_loaderLock;
KinectSensor::DriverLoader s_testLoader;
std::atomic<uint32_t> s_driverLoads{0};

std::filesystem::path ExeDir()
{
#if defined(_WIN32)
    wchar_t buf[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    return n ? std::filesystem::path(std::wstring(buf, n)).parent_path() : std::filesystem::path();
#else
    std::error_code ec;
    const auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path() : p.parent_path();
#endif
}

// recomparch_kinect beside the program, loaded once and kept (its threads are all stopped by
// close(); keeping it spares a second load when the player turns the Kinect on again)
const RkDriver* LoadLibraryDriver(std::string& why)
{
    static std::mutex lock;
    static const RkDriver* driver = nullptr;
    std::lock_guard g(lock);
    if (driver) return driver;
#if defined(_WIN32)
    const auto path = ExeDir() / "recomparch_kinect.dll";
    // (LOAD_WITH_ALTERED_SEARCH_PATH: its libusb-1.0.dll is found beside it)
    HMODULE lib = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!lib)
    {
        why = "no-driver (" + path.string() + " did not load, error " + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    auto entry = reinterpret_cast<RkDriverEntry>(reinterpret_cast<void*>(GetProcAddress(lib, RK_DRIVER_ENTRY)));
#else
    const auto path = ExeDir() / "librecomparch_kinect.so";
    void* lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib)
    {
        const char* e = dlerror();
        why = std::string("no-driver (") + (e ? e : path.string()) + ")";
        return nullptr;
    }
    auto entry = reinterpret_cast<RkDriverEntry>(dlsym(lib, RK_DRIVER_ENTRY));
#endif
    const RkDriver* d = entry ? entry(RK_DRIVER_ABI) : nullptr;
    if (!d || d->abi != RK_DRIVER_ABI || d->struct_size < sizeof(RkDriver) || !d->open || !d->next || !d->close)
    {
        why = "no-driver (" + path.string() + " is not a driver of this version)";
        return nullptr;
    }
    driver = d;
    return driver;
}

const RkDriver* LoadDriver(std::string& why)
{
    s_driverLoads++;
    KinectSensor::DriverLoader test;
    {
        std::lock_guard g(s_loaderLock);
        test = s_testLoader;
    }
    return test ? test(why) : LoadLibraryDriver(why);
}
}  // namespace

void KinectSensor::SetDriverLoaderForTest(DriverLoader loader)
{
    std::lock_guard g(s_loaderLock);
    s_testLoader = std::move(loader);
}

uint32_t KinectSensor::DriverLoads() { return s_driverLoads.load(); }

bool KinectSensor::DriverAvailable(std::string& why) { return LoadDriver(why) != nullptr; }

const char* KinectSensor::DriverFileName()
{
#if defined(_WIN32)
    return "recomparch_kinect.dll";
#else
    return "librecomparch_kinect.so";
#endif
}

std::unique_ptr<KinectSensor> KinectSensor::Open(uint32_t model, std::string& why)
{
    if (model != RK_MODEL_V1 && model != RK_MODEL_V2)
    {
        why = "unknown-model";
        return nullptr;
    }
    const RkDriver* driver = LoadDriver(why);
    if (!driver) return nullptr;
    char reason[256] = {};
    void* device = driver->open(model, reason, sizeof(reason));
    if (!device)
    {
        why = reason[0] ? reason : "no-sensor";
        return nullptr;
    }
    // The pose model makes the skeleton; without it the game still gets the depth picture (with
    // nobody marked in it), and the hub says why.
    std::string poseWhy;
    std::unique_ptr<PoseEstimator> estimator = PoseEstimator::Open(poseWhy);
    if (!estimator) why = poseWhy;
    return std::unique_ptr<KinectSensor>(new KinectSensor(driver, device, model, std::move(estimator)));
}

KinectSensor::KinectSensor(const RkDriver* driver, void* device, uint32_t model, std::unique_ptr<PoseEstimator> estimator)
    : m_driver(driver), m_device(device), m_model(model), m_estimator(std::move(estimator)), m_tracker(model)
{
    m_worker = std::thread([this] { Run(); });
}

KinectSensor::~KinectSensor()
{
    m_stopping = true;
    if (m_worker.joinable()) m_worker.join();
    m_driver->close(m_device);
}

void KinectSensor::Run()
{
    uint64_t lastDepth = 0;
    std::vector<Body> bodies;
    while (!m_stopping)
    {
        RkFrame f{};
        f.struct_size = sizeof(f);
        const int r = m_driver->next(m_device, 200, &f);
        if (r < 0)
        {
            std::lock_guard g(m_lock);
            m_failure = "the sensor stopped (unplugged?)";
            m_haveBodies = false;
            break;
        }
        if (r == 0) continue;
        m_tracker.Step(f, m_estimator.get(), SensorNowUs());
        bodies = m_tracker.Bodies();
        m_smoother.Apply(bodies);   // the library's NuiTransformSmooth, once (sensor_smooth.h)
        std::lock_guard g(m_lock);
        m_bodies = bodies;
        m_bodiesUs = m_tracker.BodiesUs();
        m_haveBodies = true;
        if (m_tracker.DepthCount() != lastDepth)
        {
            lastDepth = m_tracker.DepthCount();
            m_depth = m_tracker.Depth();
        }
    }
}

bool KinectSensor::Bodies(std::vector<Body>& out, uint64_t& seenUs)
{
    std::lock_guard g(m_lock);
    if (!m_haveBodies) return false;
    out = m_bodies;
    seenUs = m_bodiesUs;
    return true;
}

bool KinectSensor::Depth(std::vector<uint16_t>& out)
{
    std::lock_guard g(m_lock);
    if (m_depth.empty()) return false;
    out = m_depth;
    return true;
}

std::string KinectSensor::Failure() const
{
    std::lock_guard g(m_lock);
    return m_failure;
}
}  // namespace motion
