// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_kinect's one export (runtime/motion/kinect_driver.h). RecompArch's own code.
#include "driver.h"

#include <cstdarg>
#include <cstdio>

#if defined(_WIN32)
#define RK_EXPORT extern "C" __declspec(dllexport)
#else
#define RK_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace rk
{
void Log(const char* format, ...)
{
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    std::fprintf(stderr, "kinect: %s\n", line);
    std::fflush(stderr);
}
}  // namespace rk

namespace
{
void* Open(uint32_t model, char* why, uint32_t whySize)
{
    std::string reason;
    std::unique_ptr<rk::Sensor> s;
    try
    {
        s = model == RK_MODEL_V1 ? rk::OpenV1(reason) : model == RK_MODEL_V2 ? rk::OpenV2(reason) : nullptr;
        if (!s && reason.empty()) reason = "unknown-model";
    }
    catch (...)
    {
        s.reset();
        reason = "start-failed (exception)";
    }
    if (!s && why && whySize)
    {
        std::strncpy(why, reason.c_str(), whySize - 1);
        why[whySize - 1] = 0;
    }
    return s.release();
}

int Next(void* sensor, uint32_t timeoutMs, RkFrame* out)
{
    if (!sensor || !out || out->struct_size < sizeof(RkFrame)) return -1;
    try
    {
        return static_cast<rk::Sensor*>(sensor)->Next(timeoutMs, *out);
    }
    catch (...)
    {
        return -1;
    }
}

void Close(void* sensor) { delete static_cast<rk::Sensor*>(sensor); }

const RkDriver kDriver = {sizeof(RkDriver), RK_DRIVER_ABI, "libfreenect 0.7.5, libfreenect2 0.2.1", Open, Next, Close};
}  // namespace

RK_EXPORT const RkDriver* recomparch_kinect_driver(uint32_t abi) { return abi == RK_DRIVER_ABI ? &kDriver : nullptr; }
