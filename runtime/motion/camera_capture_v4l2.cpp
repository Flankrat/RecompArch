// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/camera_capture_v4l2.cpp, commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): RecompArch's names and log; every step goes
// through camera_gate.h; the chosen camera comes from the caller (the game's camera_device).
//
// The webcam on Linux, through V4L2 with memory-mapped buffers. BGRA is asked for first (few
// cameras offer it), then YUY2, then NV12, which camera_capture.cpp converts.
#include "motion/camera_capture.h"
#include "motion/camera_gate.h"

#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace motion
{
namespace
{
int Ioctl(int fd, unsigned long request, void* arg)
{
    int r = 0;
    do r = ioctl(fd, request, arg);
    while (r == -1 && errno == EINTR);
    return r;
}

class V4L2Camera final : public CameraCapture
{
public:
    struct Buffer
    {
        void* start = nullptr;
        size_t length = 0;
    };
    V4L2Camera(int fd, std::vector<Buffer> buffers, std::string name, CameraPixels format, uint32_t width, uint32_t height,
               uint32_t stride)
        : m_fd(fd), m_buffers(std::move(buffers)), m_name(std::move(name)), m_format(format), m_width(width), m_height(height),
          m_stride(stride)
    {
    }
    ~V4L2Camera() override
    {
        v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        Ioctl(m_fd, VIDIOC_STREAMOFF, &type);
        for (const Buffer& b : m_buffers) munmap(b.start, b.length);
        close(m_fd);
    }
    bool Next(CameraFrame& frame) override
    {
        // non-blocking: no picture yet leaves the last one in place
        v4l2_buffer taken{};
        taken.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        taken.memory = V4L2_MEMORY_MMAP;
        if (Ioctl(m_fd, VIDIOC_DQBUF, &taken) == -1) return false;
        bool converted = false;
        if (taken.index < m_buffers.size())
        {
            const Buffer& b = m_buffers[taken.index];
            const size_t used = taken.bytesused ? taken.bytesused : b.length;
            converted = ConvertCameraPixels(m_format, {static_cast<const uint8_t*>(b.start), used}, m_width, m_height, m_stride, frame);
        }
        Ioctl(m_fd, VIDIOC_QBUF, &taken);
        if (converted) frame.number = ++m_number;
        return converted;
    }
    const std::string& Name() const override { return m_name; }

private:
    int m_fd;
    std::vector<Buffer> m_buffers;
    std::string m_name;
    CameraPixels m_format;
    uint32_t m_width, m_height, m_stride;
    uint64_t m_number = 0;
};

// /dev/video0 upwards, keeping the nodes that capture (the numbers aren't always consecutive and
// some nodes are metadata, not cameras). The path is part of the name.
std::vector<std::pair<std::string, std::string>> CaptureNodes()
{
    std::vector<std::pair<std::string, std::string>> found;
    for (int i = 0; i < 16; ++i)
    {
        const std::string path = "/dev/video" + std::to_string(i);
        const int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK);
        if (fd == -1) continue;
        v4l2_capability cap{};
        if (Ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0 && (cap.capabilities & V4L2_CAP_VIDEO_CAPTURE) && (cap.capabilities & V4L2_CAP_STREAMING))
            found.emplace_back(path, path + " (" + reinterpret_cast<const char*>(cap.card) + ")");
        close(fd);
    }
    return found;
}
}  // namespace

std::vector<std::string> CameraCapture::Devices()
{
    CameraGate::Note(CameraStep::list_devices);
    std::vector<std::string> names;
    for (const auto& node : CaptureNodes()) names.push_back(node.second);
    return names;
}

std::unique_ptr<CameraCapture> CameraCapture::Open(uint32_t width, uint32_t height, const std::string& wanted, std::string& why)
{
    CameraGate::Note(CameraStep::list_devices);
    CameraGate::Note(CameraStep::open_device);
    // looked up again here: a camera unplugged in between renumbers the rest
    const auto nodes = CaptureNodes();
    if (nodes.empty())
    {
        why = "no camera";
        return nullptr;
    }
    std::vector<std::string> names;
    for (const auto& n : nodes) names.push_back(n.second);
    const auto& node = nodes[CameraDeviceIndex(names, wanted)];
    const int fd = ::open(node.first.c_str(), O_RDWR | O_NONBLOCK);
    if (fd == -1)
    {
        why = "can't open " + node.first + ": " + std::strerror(errno);
        return nullptr;
    }
    const auto giveUp = [&](const char* step) -> std::unique_ptr<CameraCapture> {
        why = std::string(step) + " (" + node.first + ")";
        close(fd);
        return nullptr;
    };
    v4l2_capability cap{};
    if (Ioctl(fd, VIDIOC_QUERYCAP, &cap) == -1 || !(cap.capabilities & V4L2_CAP_VIDEO_CAPTURE) || !(cap.capabilities & V4L2_CAP_STREAMING))
        return giveUp("not a streaming camera");

    CameraPixels format = CameraPixels::bgra;
    v4l2_format fmt{};
    bool settled = false;
    for (const auto& [fourcc, pixels] : {std::pair{V4L2_PIX_FMT_ABGR32, CameraPixels::bgra}, std::pair{V4L2_PIX_FMT_YUYV, CameraPixels::yuy2},
                                         std::pair{V4L2_PIX_FMT_NV12, CameraPixels::nv12}})
    {
        fmt = {};
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        fmt.fmt.pix.width = width;
        fmt.fmt.pix.height = height;
        fmt.fmt.pix.pixelformat = fourcc;
        fmt.fmt.pix.field = V4L2_FIELD_NONE;
        if (Ioctl(fd, VIDIOC_S_FMT, &fmt) == -1) continue;
        if (fmt.fmt.pix.pixelformat != fourcc) continue;   // the driver chose another
        format = pixels;
        settled = true;
        break;
    }
    if (!settled) return giveUp("no picture format this reads");

    v4l2_requestbuffers request{};
    request.count = 4;
    request.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    request.memory = V4L2_MEMORY_MMAP;
    if (Ioctl(fd, VIDIOC_REQBUFS, &request) == -1 || request.count < 2) return giveUp("no capture buffers");
    std::vector<V4L2Camera::Buffer> buffers;
    const auto unmap = [&] {
        for (const auto& b : buffers) munmap(b.start, b.length);
    };
    for (uint32_t i = 0; i < request.count; ++i)
    {
        v4l2_buffer d{};
        d.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        d.memory = V4L2_MEMORY_MMAP;
        d.index = i;
        if (Ioctl(fd, VIDIOC_QUERYBUF, &d) == -1) return unmap(), giveUp("buffer query");
        void* start = mmap(nullptr, d.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, d.m.offset);
        if (start == MAP_FAILED) return unmap(), giveUp("buffer map");
        buffers.push_back({start, d.length});
        if (Ioctl(fd, VIDIOC_QBUF, &d) == -1) return unmap(), giveUp("buffer queue");
    }
    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (Ioctl(fd, VIDIOC_STREAMON, &type) == -1) return unmap(), giveUp("stream on");
    CameraLogf("camera: %ux%u %s\n", fmt.fmt.pix.width, fmt.fmt.pix.height,   // (without its name: camera_gate.cpp Opened)
                 format == CameraPixels::bgra ? "bgra" : format == CameraPixels::yuy2 ? "yuy2" : "nv12");
    return std::make_unique<V4L2Camera>(fd, std::move(buffers), node.second, format, fmt.fmt.pix.width, fmt.fmt.pix.height,
                                        fmt.fmt.pix.bytesperline);
}
}  // namespace motion
