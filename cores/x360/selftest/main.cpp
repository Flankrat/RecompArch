// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// recomparch_x360_check: shows that the Xbox 360 core builds (Clang, the ReXGlue SDK and its
// runtime libraries) without any game. Prints the SDK version and exits.
//
// Started by RecompArch's pad bridge (RECOMP_PAD_BRIDGE set; the bridge's test,
// RECOMP_BRIDGE_TEST, gives port 1 a known state), it also reads the controllers through the
// games' bridge driver (host/pad_bridge_driver.h) and prints them, and sends port 1 a rumble
// the bridge logs: the whole path a game's input takes, without a game.
#include <rex/version.h>

#include <cstdio>
#include <cstdlib>
#include <thread>

#include "pad_bridge_driver.h"

int main()
{
    std::printf("RecompArch Xbox 360 core: ReXGlue SDK %s\n", REXGLUE_VERSION_STRING);
    if (!std::getenv(RA_BRIDGE_ENV)) return 0;
    recomparch::PadBridgeDriver driver;
    if (!driver.Attach())
    {
        std::printf("pad bridge: cannot open it\n");
        return 2;
    }
    // (the bridge's first update may still be on its way)
    std::vector<rex::hid::PadDevice> devices;
    for (int i = 0; i < 100 && devices.empty(); i++)
    {
        driver.EnumerateDevices(devices);
        if (devices.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::printf("pad bridge: %zu controller(s), revision %llu\n", devices.size(),
                (unsigned long long)driver.GetDeviceRevision());
    for (const rex::hid::PadDevice& d : devices)
    {
        auto st = driver.GetDeviceState(d.id);
        if (!st) continue;
        std::printf("pad bridge: %s buttons %04X lx %d ly %d lt %d\n", d.name.c_str(), st->buttons, st->thumb_lx,
                    st->thumb_ly, st->left_trigger);
    }
    if (!devices.empty())
    {
        (void)driver.SetDeviceVibration(devices[0].id, rex::hid::PadVibration{ 1234, 5678 });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));   // (the bridge sees it)
    }
    std::fflush(stdout);
    return devices.empty() ? 3 : 0;
}
