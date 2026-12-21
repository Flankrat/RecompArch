// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/camera_capture.cpp, commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): RecompArch's names; the saved camera controls and
// the SFR_CAMERA_DEVICE variable are left out (the choice is the game's camera_device setting);
// OpenRecordedPicture (the test stand-in) is RecompArch's own.
#include "motion/camera_capture.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>

namespace motion
{
namespace
{
// BT.601 studio range, which is what a webcam delivers.
uint8_t ClampByte(int value) { return uint8_t(value < 0 ? 0 : value > 255 ? 255 : value); }

void WritePixel(uint8_t* out, int y, int u, int v)
{
    const int c = (y - 16) * 298, d = u - 128, e = v - 128;
    out[0] = ClampByte((c + 516 * d + 128) >> 8);            // blue
    out[1] = ClampByte((c - 100 * d - 208 * e + 128) >> 8);  // green
    out[2] = ClampByte((c + 409 * e + 128) >> 8);            // red
    out[3] = 255;
}
}  // namespace

bool ConvertCameraPixels(CameraPixels format, std::span<const uint8_t> source, uint32_t width, uint32_t height,
                         uint32_t stride, CameraFrame& frame)
{
    if (!width || !height || width % 2 || height % 2) return false;
    const uint32_t packed = format == CameraPixels::bgra ? width * 4 : format == CameraPixels::yuy2 ? width * 2 : width;
    if (!stride) stride = packed;
    if (stride < packed) return false;
    const uint64_t needed = format == CameraPixels::nv12 ? uint64_t(stride) * height + uint64_t(stride) * (height / 2)
                                                         : uint64_t(stride) * height;
    if (source.size() < needed) return false;

    frame.width = width;
    frame.height = height;
    frame.bgra.assign(size_t(width) * height * 4, 0);
    uint8_t* const out = frame.bgra.data();
    for (uint32_t row = 0; row < height; ++row)
    {
        const uint8_t* const line = source.data() + uint64_t(row) * stride;
        uint8_t* const target = out + uint64_t(row) * width * 4;
        switch (format)
        {
        case CameraPixels::bgra:
            std::memcpy(target, line, size_t(width) * 4);
            for (uint32_t x = 0; x < width; ++x) target[x * 4 + 3] = 255;
            break;
        case CameraPixels::yuy2:
            // Y0 U Y1 V: one chroma pair for two pixels
            for (uint32_t x = 0; x < width; x += 2)
            {
                const int u = line[x * 2 + 1], v = line[x * 2 + 3];
                WritePixel(target + x * 4, line[x * 2], u, v);
                WritePixel(target + (x + 1) * 4, line[x * 2 + 2], u, v);
            }
            break;
        case CameraPixels::nv12:
        {
            // a Y plane, then one of interleaved U and V at half size
            const uint8_t* const chroma = source.data() + uint64_t(stride) * height + uint64_t(row / 2) * stride;
            for (uint32_t x = 0; x < width; ++x) WritePixel(target + x * 4, line[x], chroma[(x / 2) * 2], chroma[(x / 2) * 2 + 1]);
            break;
        }
        }
    }
    return true;
}

bool ConvertCameraYuv420(const CameraYuvPlanes& planes, uint32_t width, uint32_t height, uint32_t rotation,
                         CameraFrame& frame)
{
    if (!width || !height || width % 2 || height % 2 || rotation % 90 || rotation >= 360) return false;
    if (planes.y_row < width || !planes.uv_pixel || planes.uv_row < (width / 2 - 1) * planes.uv_pixel + 1) return false;
    const uint64_t luma = uint64_t(height - 1) * planes.y_row + width;
    const uint64_t chroma = uint64_t(height / 2 - 1) * planes.uv_row + uint64_t(width / 2 - 1) * planes.uv_pixel + 1;
    if (planes.y.size() < luma || planes.u.size() < chroma || planes.v.size() < chroma) return false;

    const bool sideways = rotation == 90 || rotation == 270;
    const uint32_t outW = sideways ? height : width, outH = sideways ? width : height;
    frame.width = outW;
    frame.height = outH;
    frame.bgra.assign(size_t(outW) * outH * 4, 0);
    uint8_t* const out = frame.bgra.data();
    for (uint32_t oy = 0; oy < outH; ++oy)
        for (uint32_t ox = 0; ox < outW; ++ox)
        {
            // the source pixel that lands here once turned clockwise
            uint32_t sx = ox, sy = oy;
            if (rotation == 90) sx = oy, sy = height - 1 - ox;
            else if (rotation == 180) sx = width - 1 - ox, sy = height - 1 - oy;
            else if (rotation == 270) sx = width - 1 - oy, sy = ox;
            const uint64_t c = uint64_t(sy / 2) * planes.uv_row + uint64_t(sx / 2) * planes.uv_pixel;
            WritePixel(out + (size_t(oy) * outW + ox) * 4, planes.y[uint64_t(sy) * planes.y_row + sx], planes.u[c], planes.v[c]);
        }
    return true;
}

uint32_t CameraUprightRotation(uint32_t sensorOrientation, bool frontFacing, uint32_t displayRotation)
{
    sensorOrientation %= 360;
    displayRotation %= 360;
    return frontFacing ? (sensorOrientation + displayRotation) % 360 : (sensorOrientation + 360 - displayRotation) % 360;
}

CameraCapture::~CameraCapture() = default;

namespace
{
// (RecompArch's own) one recorded picture, again and again, at the camera's pace
class RecordedPicture final : public CameraCapture
{
public:
    RecordedPicture(CameraFrame picture, std::string name) : m_picture(std::move(picture)), m_name(std::move(name)) {}
    bool Next(CameraFrame& frame) override
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
        frame = m_picture;
        frame.number = ++m_number;
        return true;
    }
    const std::string& Name() const override { return m_name; }

private:
    CameraFrame m_picture;
    std::string m_name;
    uint64_t m_number = 0;
};
}  // namespace

std::unique_ptr<CameraCapture> OpenRecordedPicture(const std::string& path, std::string& why)
{
    std::ifstream f(path, std::ios::binary);
    std::string magic;
    int w = 0, h = 0, max = 0;
    if (!(f >> magic >> w >> h >> max) || magic != "P6" || max != 255 || w <= 0 || h <= 0 || w % 2 || h % 2)
    {
        why = "not a binary PPM with an even size: " + path;
        return nullptr;
    }
    f.get();
    std::vector<uint8_t> rgb(size_t(w) * h * 3);
    if (!f.read((char*)rgb.data(), (std::streamsize)rgb.size()))
    {
        why = "a short PPM: " + path;
        return nullptr;
    }
    CameraFrame frame;
    frame.width = uint32_t(w), frame.height = uint32_t(h);
    frame.bgra.resize(size_t(w) * h * 4);
    for (size_t i = 0; i < size_t(w) * h; i++)
    {
        frame.bgra[i * 4 + 0] = rgb[i * 3 + 2];
        frame.bgra[i * 4 + 1] = rgb[i * 3 + 1];
        frame.bgra[i * 4 + 2] = rgb[i * 3 + 0];
        frame.bgra[i * 4 + 3] = 255;
    }
    return std::make_unique<RecordedPicture>(std::move(frame), "recorded picture (test)");
}

size_t CameraDeviceIndex(const std::vector<std::string>& names, const std::string& wanted)
{
    if (names.empty() || wanted.empty()) return 0;
    // digits are a place in the list and nothing else (a name has digits too: "Live Gamer Portable 2")
    if (std::all_of(wanted.begin(), wanted.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
    {
        const unsigned long place = std::strtoul(wanted.c_str(), nullptr, 10);
        return place < names.size() ? size_t(place) : 0;
    }
    for (size_t i = 0; i < names.size(); ++i)
        if (names[i] == wanted) return i;
    for (size_t i = 0; i < names.size(); ++i)
        if (names[i].find(wanted) != std::string::npos) return i;
    return 0;
}
}  // namespace motion
