// SPDX-License-Identifier: GPL-3.0-or-later
// The camera rules (camera_gate.h). RecompArch's own code.
#include "motion/camera_gate.h"

#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace motion
{
namespace
{
std::array<std::atomic<uint32_t>, (size_t)CameraStep::count> s_counts{};
std::mutex s_lock;
std::string s_name;
bool s_on = false;
std::atomic<uint32_t> s_generation{0};
CameraGate::OffHandler s_off;

const char* StepName(CameraStep s)
{
    switch (s)
    {
    case CameraStep::list_devices: return "list the cameras";
    case CameraStep::open_device: return "open a camera";
    case CameraStep::permission: return "ask for the camera permission";
    case CameraStep::load_runtime: return "load ONNX Runtime";
    case CameraStep::load_model: return "load a pose model";
    default: return "?";
    }
}
}  // namespace

void CameraGate::Note(CameraStep step)
{
    if (step >= CameraStep::count) return;
    // (stderr: the program's log takes it in; this file has no dependency on the log module, so the
    // tests link it alone)
    if (s_counts[(size_t)step].fetch_add(1) == 0) CameraLogf("camera: %s (the player chose a camera mode)\n", StepName(step));
}

uint32_t CameraGate::Count(CameraStep step) { return step < CameraStep::count ? s_counts[(size_t)step].load() : 0; }

uint32_t CameraGate::TotalCount()
{
    uint32_t n = 0;
    for (auto& c : s_counts) n += c.load();
    return n;
}

void CameraGate::ResetCountsForTest()
{
    for (auto& c : s_counts) c = 0;
}

void CameraGate::Opened(const std::string& name)
{
    {
        std::lock_guard g(s_lock);
        s_on = true;
        s_name = name;
    }
    s_generation++;
    CameraLogf("camera: on\n");   // (not its name, often "<somebody>'s phone": the log goes into crash reports)
}

void CameraGate::Closed()
{
    {
        std::lock_guard g(s_lock);
        if (!s_on) return;
        s_on = false;
        s_name.clear();
    }
    s_generation++;
    CameraLogf("camera: off\n");
}

bool CameraGate::IsOn()
{
    std::lock_guard g(s_lock);
    return s_on;
}

std::string CameraGate::OnName()
{
    std::lock_guard g(s_lock);
    return s_name;
}

uint32_t CameraGate::Generation() { return s_generation.load(); }

void CameraGate::TurnOff()
{
    OffHandler h;
    {
        std::lock_guard g(s_lock);
        h = s_off;
    }
    if (h) h();
    Closed();
}

void CameraGate::SetOffHandler(OffHandler handler)
{
    std::lock_guard g(s_lock);
    s_off = std::move(handler);
}

namespace
{
std::atomic<CameraGate::LogSink> s_sink{nullptr};
}

void CameraGate::SetLogSink(LogSink sink) { s_sink = sink; }

void CameraLogf(const char* format, ...)
{
    char line[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    // (one line, without its newline)
    size_t n = std::strlen(line);
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
    if (CameraGate::LogSink sink = s_sink.load()) sink(line);
    else std::fprintf(stderr, "%s\n", line);
}
}  // namespace motion
