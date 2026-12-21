// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/camera_capture_android.cpp, commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): no SDL (RecompArch's app is its own): the CAMERA
// permission is asked by the app's settings at the moment the player picks Webcam
// (SettingsActivity.kt), never from here, so a camera without it fails to open with a reason;
// the game is held in landscape (the display's turn taken as 90 degrees); every step goes
// through camera_gate.h.
//
// The phone's cameras through the NDK's Camera2 API and an image reader: YUV_420_888 pictures,
// turned upright and converted in camera_capture.cpp.
#include "motion/camera_capture.h"
#include "motion/camera_gate.h"

#include <camera/NdkCameraCaptureSession.h>
#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace motion
{
namespace
{
struct CameraInfo
{
    std::string id, name;
    bool front = false;
    int32_t orientation = 0;   // SENSOR_ORIENTATION
};

std::vector<CameraInfo> ListCameras(ACameraManager* manager)
{
    std::vector<CameraInfo> cameras;
    ACameraIdList* ids = nullptr;
    if (ACameraManager_getCameraIdList(manager, &ids) != ACAMERA_OK || !ids) return cameras;
    for (int i = 0; i < ids->numCameras; ++i)
    {
        ACameraMetadata* metadata = nullptr;
        if (ACameraManager_getCameraCharacteristics(manager, ids->cameraIds[i], &metadata) != ACAMERA_OK) continue;
        CameraInfo info;
        info.id = ids->cameraIds[i];
        ACameraMetadata_const_entry entry{};
        uint8_t facing = ACAMERA_LENS_FACING_BACK;
        if (ACameraMetadata_getConstEntry(metadata, ACAMERA_LENS_FACING, &entry) == ACAMERA_OK && entry.count) facing = entry.data.u8[0];
        info.front = facing == ACAMERA_LENS_FACING_FRONT;
        if (ACameraMetadata_getConstEntry(metadata, ACAMERA_SENSOR_ORIENTATION, &entry) == ACAMERA_OK && entry.count)
            info.orientation = entry.data.i32[0];
        const char* side = facing == ACAMERA_LENS_FACING_FRONT ? "Front" : facing == ACAMERA_LENS_FACING_BACK ? "Back" : "External";
        info.name = std::string(side) + " camera " + info.id;
        cameras.push_back(std::move(info));
        ACameraMetadata_free(metadata);
    }
    ACameraManager_deleteCameraIdList(ids);
    return cameras;
}

// The YUV size nearest the one asked for among those the camera offers.
std::pair<int32_t, int32_t> NearestSize(ACameraManager* manager, const std::string& id, uint32_t width, uint32_t height)
{
    std::pair<int32_t, int32_t> best{int32_t(width), int32_t(height)};
    ACameraMetadata* metadata = nullptr;
    if (ACameraManager_getCameraCharacteristics(manager, id.c_str(), &metadata) != ACAMERA_OK) return best;
    ACameraMetadata_const_entry entry{};
    if (ACameraMetadata_getConstEntry(metadata, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &entry) == ACAMERA_OK)
    {
        const double wanted = double(width) * height;
        double closest = -1;
        // four values each: format, width, height, input or output
        for (uint32_t i = 0; i + 3 < entry.count; i += 4)
        {
            const int32_t* c = entry.data.i32 + i;
            if (c[0] != AIMAGE_FORMAT_YUV_420_888 || c[3] != ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT) continue;
            const double difference = std::fabs(double(c[1]) * c[2] - wanted);
            if (closest < 0 || difference < closest) closest = difference, best = {c[1], c[2]};
        }
    }
    ACameraMetadata_free(metadata);
    return best;
}

uint64_t NowMs()
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

class AndroidCamera final : public CameraCapture
{
public:
    ~AndroidCamera() override
    {
        CloseConnection();
        if (m_manager) ACameraManager_delete(m_manager);
    }
    bool Start(ACameraManager* manager, const CameraInfo& camera, uint32_t width, uint32_t height, std::string& why)
    {
        m_manager = manager;
        m_camera = camera;
        m_width = width, m_height = height;
        return OpenConnection(why);
    }
    const std::string& Name() const override { return m_camera.name; }

    bool Next(CameraFrame& frame) override
    {
        if (m_lost.load() || !m_device)
        {
            // closing the device stops capture and drains callbacks; then try again once a second
            CloseConnection();
            const uint64_t now = NowMs();
            if (now < m_retryAt) return false;
            m_retryAt = now + 1000;
            std::string why;
            if (!OpenConnection(why))
            {
                CloseConnection();
                return false;
            }
        }
        if (m_lost.load()) return false;
        AImage* image = nullptr;
        if (AImageReader_acquireLatestImage(m_reader, &image) != AMEDIA_OK || !image) return false;
        bool converted = false;
        int32_t width = 0, height = 0, planes = 0;
        AImage_getWidth(image, &width);
        AImage_getHeight(image, &height);
        AImage_getNumberOfPlanes(image, &planes);
        if (planes == 3 && width > 0 && height > 0)
        {
            uint8_t* data[3] = {};
            int length[3] = {};
            int32_t row[3] = {}, pixel[3] = {};
            bool read = true;
            for (int p = 0; p < 3; ++p)
                read = read && AImage_getPlaneData(image, p, &data[p], &length[p]) == AMEDIA_OK &&
                       AImage_getPlaneRowStride(image, p, &row[p]) == AMEDIA_OK && AImage_getPlanePixelStride(image, p, &pixel[p]) == AMEDIA_OK;
            if (read && row[1] == row[2] && pixel[1] == pixel[2])
            {
                CameraYuvPlanes yuv;
                yuv.y = {data[0], size_t(length[0])};
                yuv.u = {data[1], size_t(length[1])};
                yuv.v = {data[2], size_t(length[2])};
                yuv.y_row = uint32_t(row[0]);
                yuv.uv_row = uint32_t(row[1]);
                yuv.uv_pixel = uint32_t(pixel[1]);
                // (the game is held in landscape: the screen turned 90 degrees from a phone's natural portrait)
                converted = ConvertCameraYuv420(yuv, uint32_t(width), uint32_t(height),
                                                CameraUprightRotation(uint32_t(m_camera.orientation), m_camera.front, 90), frame);
            }
        }
        AImage_delete(image);
        if (converted) frame.number = ++m_number;
        return converted;
    }

private:
    bool OpenConnection(std::string& why)
    {
        m_lost.store(false);
        const auto [w, h] = NearestSize(m_manager, m_camera.id, m_width, m_height);
        if (AImageReader_new(w, h, AIMAGE_FORMAT_YUV_420_888, 3, &m_reader) != AMEDIA_OK) return Fail(why, "image reader");
        ANativeWindow* window = nullptr;
        if (AImageReader_getWindow(m_reader, &window) != AMEDIA_OK || !window) return Fail(why, "reader window");
        m_deviceCallbacks = {this, Disconnected, Error};
        const camera_status_t opened = ACameraManager_openCamera(m_manager, m_camera.id.c_str(), &m_deviceCallbacks, &m_device);
        if (opened == ACAMERA_ERROR_PERMISSION_DENIED)
            return Fail(why, "the app may not use the camera (pick Webcam again in the game's settings to allow it)");
        if (opened != ACAMERA_OK) return Fail(why, "open");
        if (ACaptureSessionOutputContainer_create(&m_container) != ACAMERA_OK || ACaptureSessionOutput_create(window, &m_output) != ACAMERA_OK ||
            ACaptureSessionOutputContainer_add(m_container, m_output) != ACAMERA_OK ||
            ACameraOutputTarget_create(window, &m_target) != ACAMERA_OK ||
            ACameraDevice_createCaptureRequest(m_device, TEMPLATE_PREVIEW, &m_request) != ACAMERA_OK ||
            ACaptureRequest_addTarget(m_request, m_target) != ACAMERA_OK)
            return Fail(why, "capture request");
        m_sessionCallbacks = {this, SessionClosed, SessionState, SessionState};
        {
            std::lock_guard g(m_sessionLock);
            if (ACameraDevice_createCaptureSession(m_device, m_container, &m_sessionCallbacks, &m_session) != ACAMERA_OK)
                return Fail(why, "capture session");
            if (m_lost.load() || !m_session || ACameraCaptureSession_setRepeatingRequest(m_session, nullptr, 1, &m_request, nullptr) != ACAMERA_OK)
                return Fail(why, "repeating request");
        }
        CameraLogf("camera: %s, %dx%d, sensor at %d degrees\n", m_camera.name.c_str(), w, h, m_camera.orientation);
        return true;
    }
    static void Disconnected(void* c, ACameraDevice*) { static_cast<AndroidCamera*>(c)->m_lost.store(true); }
    static void Error(void* c, ACameraDevice*, int) { static_cast<AndroidCamera*>(c)->m_lost.store(true); }
    static void SessionClosed(void* c, ACameraCaptureSession*)
    {
        auto* self = static_cast<AndroidCamera*>(c);
        self->m_lost.store(true);
        std::lock_guard g(self->m_sessionLock);
        self->m_session = nullptr;
    }
    static void SessionState(void*, ACameraCaptureSession*) {}

    void CloseConnection()
    {
        m_lost.store(true);
        // the device first: it stops capture and drains its callbacks (onClosed may already be on its way)
        if (m_device) ACameraDevice_close(std::exchange(m_device, nullptr));
        {
            std::lock_guard g(m_sessionLock);
            if (m_session) ACameraCaptureSession_close(std::exchange(m_session, nullptr));
        }
        if (m_request) ACaptureRequest_free(std::exchange(m_request, nullptr));
        if (m_target) ACameraOutputTarget_free(std::exchange(m_target, nullptr));
        if (m_container && m_output) ACaptureSessionOutputContainer_remove(m_container, m_output);
        if (m_output) ACaptureSessionOutput_free(std::exchange(m_output, nullptr));
        if (m_container) ACaptureSessionOutputContainer_free(std::exchange(m_container, nullptr));
        if (m_reader) AImageReader_delete(std::exchange(m_reader, nullptr));
    }
    bool Fail(std::string& why, const char* step)
    {
        why = std::string("camera: ") + step;
        return false;
    }

    ACameraManager* m_manager = nullptr;
    AImageReader* m_reader = nullptr;
    ACameraDevice* m_device = nullptr;
    ACaptureSessionOutputContainer* m_container = nullptr;
    ACaptureSessionOutput* m_output = nullptr;
    ACameraOutputTarget* m_target = nullptr;
    ACaptureRequest* m_request = nullptr;
    ACameraCaptureSession* m_session = nullptr;
    std::recursive_mutex m_sessionLock;   // (onClosed can run inside ACameraCaptureSession_close)
    ACameraDevice_StateCallbacks m_deviceCallbacks{};
    ACameraCaptureSession_stateCallbacks m_sessionCallbacks{};
    std::atomic<bool> m_lost{false};
    CameraInfo m_camera;
    uint32_t m_width = 0, m_height = 0;
    uint64_t m_retryAt = 0, m_number = 0;
};
}  // namespace

std::vector<std::string> CameraCapture::Devices()
{
    CameraGate::Note(CameraStep::list_devices);
    std::vector<std::string> names;
    ACameraManager* manager = ACameraManager_create();
    if (!manager) return names;
    for (const auto& c : ListCameras(manager)) names.push_back(c.name);
    ACameraManager_delete(manager);
    return names;
}

std::unique_ptr<CameraCapture> CameraCapture::Open(uint32_t width, uint32_t height, const std::string& wanted, std::string& why)
{
    CameraGate::Note(CameraStep::list_devices);
    CameraGate::Note(CameraStep::open_device);
    ACameraManager* manager = ACameraManager_create();
    if (!manager) return why = "no camera service", nullptr;
    const auto cameras = ListCameras(manager);
    if (cameras.empty())
    {
        ACameraManager_delete(manager);
        why = "no camera";
        return nullptr;
    }
    std::vector<std::string> names;
    for (const auto& c : cameras) names.push_back(c.name);
    // (a phone's front camera faces the player: the default when nothing was chosen)
    size_t index = CameraDeviceIndex(names, wanted);
    if (wanted.empty())
        for (size_t i = 0; i < cameras.size(); i++)
            if (cameras[i].front)
            {
                index = i;
                break;
            }
    auto camera = std::make_unique<AndroidCamera>();
    if (!camera->Start(manager, cameras[index], width, height, why)) return nullptr;   // (the camera frees the manager)
    return camera;
}
}  // namespace motion
