// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/camera_capture.h, commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): namespace motion; a picture is pose_estimator.h's
// PoseImage; the camera's own controls (zoom / exposure / gain, FRR's tuner) are left out; every
// device listing and opening goes through camera_gate.h (the off-by-default rule and the "Camera
// on" indicator).
//
// The webcam standing in for the Kinect sensor: one per platform (camera_capture_win32.cpp:
// Media Foundation; _v4l2.cpp: Linux V4L2; _android.cpp: Camera2 through the NDK; _none.cpp:
// elsewhere). Nothing here runs until the player picks the camera mode (FRR-STUDY 5.2): no
// device is listed, no permission asked, no capture library loaded before that.
#pragma once

#include "motion/pose_estimator.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace motion
{
// One picture from the camera: BGRA, top-down, alpha 255 (pose_estimator.h's PoseImage).
using CameraFrame = PoseImage;

// What a camera delivers is rarely BGRA: the two formats every webcam offers are converted here.
enum class CameraPixels
{
    bgra,
    yuy2,
    nv12
};

// One camera picture into a frame. Rows may be padded (stride: bytes between rows; 0 = packed).
// False when the size or the stride can't hold the picture.
bool ConvertCameraPixels(CameraPixels format, std::span<const uint8_t> source, uint32_t width, uint32_t height,
                         uint32_t stride, CameraFrame& frame);

// Android's YUV_420_888: a Y plane and two half-size chroma planes, each with its row stride, and
// a pixel stride for the chroma (2 when U and V interleave, 1 when planar).
struct CameraYuvPlanes
{
    std::span<const uint8_t> y, u, v;
    uint32_t y_row = 0, uv_row = 0, uv_pixel = 1;
};
// Converts one such picture, turned clockwise by rotation (0, 90, 180, 270) on the way: a phone's
// camera sensor is mounted sideways.
bool ConvertCameraYuv420(const CameraYuvPlanes& planes, uint32_t width, uint32_t height, uint32_t rotation,
                         CameraFrame& frame);
// The clockwise turn that stands a phone camera's picture upright: from its sensor's mounting
// (Camera2's SENSOR_ORIENTATION), which way it faces, and the screen's turn (0/90/180/270).
uint32_t CameraUprightRotation(uint32_t sensorOrientation, bool frontFacing, uint32_t displayRotation);

// Which listed camera a saved choice means: a name matched whole, then as a part of one (a host
// that renames a camera slightly still finds it); digits alone are a place in the list; anything
// unknown or empty is the first (hosts list their built-in camera first).
size_t CameraDeviceIndex(const std::vector<std::string>& names, const std::string& wanted);

// An open camera. Only one is open at a time.
class CameraCapture
{
public:
    virtual ~CameraCapture();
    // The newest picture, if one came since the last call (false: frame left alone).
    virtual bool Next(CameraFrame& frame) = 0;
    // The name it was opened under.
    virtual const std::string& Name() const = 0;

    // The platform's cameras by name, in the order Open lists them (empty: none, or no capture
    // support). Lists devices: only once the player picked a camera mode (camera_gate.h counts it).
    static std::vector<std::string> Devices();
    // The camera named (CameraDeviceIndex) at about this size. Null when there is none, the
    // platform has no capture support, or the player hasn't allowed it (Android's permission is
    // asked by the app's settings when the player picks Webcam; why says which).
    static std::unique_ptr<CameraCapture> Open(uint32_t width, uint32_t height, const std::string& wanted,
                                               std::string& why);
};

// Test runs without a camera (RECOMP_CAMERA_TEST_PICTURE, family_host.cpp; the tests): a
// "camera" that hands over one recorded picture (a binary PPM) 30 times a second. Never a device.
std::unique_ptr<CameraCapture> OpenRecordedPicture(const std::string& ppmPath, std::string& why);
}  // namespace motion
