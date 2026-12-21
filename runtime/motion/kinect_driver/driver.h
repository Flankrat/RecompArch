// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_kinect, the Kinect driver library (runtime/motion/kinect_driver.h): the two
// sensors behind one small class. RecompArch's own code.
#pragma once

#include "motion/kinect_driver.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace rk
{
class Sensor
{
public:
    virtual ~Sensor() = default;
    // kinect_driver.h's next(): 1 a new picture, 0 none in time, -1 stopped
    virtual int Next(uint32_t timeoutMs, RkFrame& out) = 0;
};

// Each fails with a reason ("no-usb", "no-sensor", "start-failed", ...)
std::unique_ptr<Sensor> OpenV1(std::string& why);   // driver_freenect.cpp
std::unique_ptr<Sensor> OpenV2(std::string& why);   // driver_freenect2.cpp

// RECOMP_KINECT_MIRROR=1: the sensor's pictures are turned round (one that hands them over
// unmirrored; which way each sensor does through its open driver is still to be seen on
// hardware, as FRR notes)
inline bool MirrorPictures()
{
    static const bool mirror = [] {
        const char* v = std::getenv("RECOMP_KINECT_MIRROR");
        return v && *v == '1';
    }();
    return mirror;
}

// The library writes nothing but a line to stderr now and then (the game's log takes it)
void Log(const char* format, ...);
}  // namespace rk
