// SPDX-License-Identifier: GPL-3.0-or-later
// The library sys_io: controllers. What they do comes from lv2::Options::pad each time the program asks.
// Structures and numbers from PSL1GHT's io/pad.h (MIT).
#include "../lv2/lv2.h"

#include <algorithm>

namespace ps3::lv2
{
namespace
{
constexpr uint32_t kPadInvalid = 0x80121102, kAlreadyStarted = 0x80121103, kNotStarted = 0x80121104;
constexpr uint32_t kPorts = 7;
constexpr uint32_t kPressure = 1 << 1, kSensors = 1 << 2; // port settings
constexpr uint32_t kCanDo = 1 | 1 << 1 | 1 << 2 | 1 << 4; // a standard controller: pressure, sensors, rumble

bool s_started = false;
uint32_t s_most = 0;
struct Port
{
    uint32_t setting = 0;
    uint16_t sent[24] = {}; // what the program was told last
    bool ever = false;
};
Port s_ports[kPorts];

bool Connected(uint32_t port, Pad& pad) { return port < s_most && g_options.pad && g_options.pad(int(port), pad); }
uint32_t CountConnected()
{
    Pad pad;
    uint32_t n = 0;
    for (uint32_t k = 0; k < kPorts; k++) n += Connected(k, pad);
    return n;
}

uint32_t Init(uint32_t most)
{
    if (s_started) return kAlreadyStarted;
    if (most == 0 || most > 127) return kPadInvalid;
    s_started = true;
    s_most = std::min(most, kPorts);
    for (Port& p : s_ports) p = {};
    return kOk;
}
uint32_t Finish()
{
    if (!s_started) return kNotStarted;
    s_started = false;
    return kOk;
}
uint32_t ClearBuffer(uint32_t port)
{
    if (!s_started) return kNotStarted;
    if (port >= kPorts) return kPadInvalid;
    s_ports[port].ever = false;
    return kOk;
}
uint32_t Info(uint32_t at) // the older form: three numbers, then lists for 127 controllers
{
    if (!s_started) return kNotStarted;
    if (!Memory_Usable(at, 12 + 127 * 5)) return kPadInvalid;
    std::memset(g_memory + at, 0, 12 + 127 * 5);
    Write<uint32_t>(at, s_most);
    Write<uint32_t>(at + 4, CountConnected());
    for (uint32_t k = 0; k < kPorts; k++)
        if (Pad pad; Connected(k, pad))
        {
            Write<uint16_t>(at + 12 + 2 * k, 0x054C); // the USB numbers of the console's own controller
            Write<uint16_t>(at + 12 + 254 + 2 * k, 0x0268);
            g_memory[at + 12 + 508 + k] = 1;
        }
    return kOk;
}
uint32_t Info2(uint32_t at)
{
    if (!s_started) return kNotStarted;
    if (!Memory_Usable(at, 12 + 4 * 28)) return kPadInvalid;
    std::memset(g_memory + at, 0, 12 + 4 * 28);
    Write<uint32_t>(at, s_most);
    Write<uint32_t>(at + 4, CountConnected());
    for (uint32_t k = 0; k < kPorts; k++)
        if (Pad pad; Connected(k, pad))
        {
            Write<uint32_t>(at + 12 + 4 * k, 1);
            Write<uint32_t>(at + 40 + 4 * k, s_ports[k].setting);
            Write<uint32_t>(at + 68 + 4 * k, kCanDo);
        }
    return kOk;
}
uint32_t Capability(uint32_t port, uint32_t at)
{
    if (!s_started) return kNotStarted;
    if (port >= kPorts || !Memory_Usable(at, 128)) return kPadInvalid;
    std::memset(g_memory + at, 0, 128);
    Write<uint32_t>(at, kCanDo);
    return kOk;
}

// The length first, then 64 numbers. Nothing new since last time: length 0.
uint32_t Data(uint32_t port, uint32_t at)
{
    if (!s_started) return kNotStarted;
    if (port >= kPorts || !Memory_Usable(at, 132)) return kPadInvalid;
    std::memset(g_memory + at, 0, 132);
    Port& p = s_ports[port];
    Pad pad;
    if (!Connected(port, pad)) // (what the console answers for an empty port is unsettled)
    {
        p.ever = false;
        return kOk;
    }
    const uint32_t length = p.setting & kSensors ? 24 : p.setting & kPressure ? 20 : 8;
    uint16_t now[24] = { 0, uint16_t(0x70 | length / 2), uint16_t(pad.buttons >> 8), uint16_t(pad.buttons & 255), pad.right_x, pad.right_y, pad.left_x, pad.left_y };
    if (p.setting & kPressure) std::copy(pad.pressure, pad.pressure + 12, now + 8);
    if (p.setting & kSensors) // lying still: the middle of 0 to 1023 (what gravity does to them is unsettled)
        for (int k = 20; k < 24; k++) now[k] = 512;
    if (p.ever && std::equal(now, now + 24, p.sent)) return kOk;
    std::copy(now, now + 24, p.sent);
    p.ever = true;
    Write<uint32_t>(at, length);
    for (uint32_t k = 0; k < length; k++) Write<uint16_t>(at + 4 + 2 * k, now[k]);
    return kOk;
}
uint32_t DataExtra(uint32_t port, uint32_t type, uint32_t at)
{
    if (type) Write<uint32_t>(type, 0);
    return Data(port, at);
}
uint32_t SetPort(uint32_t port, uint32_t setting)
{
    if (!s_started) return kNotStarted;
    if (port >= kPorts) return kPadInvalid;
    s_ports[port].setting = setting & (kPressure | kSensors);
    return kOk;
}
uint32_t SetOne(uint32_t port, uint32_t bit, uint32_t on)
{
    if (port >= kPorts || on > 1) return s_started ? kPadInvalid : kNotStarted;
    return SetPort(port, on ? s_ports[port].setting | bit : s_ports[port].setting & ~bit);
}
uint32_t SetPressure(uint32_t port, uint32_t on) { return SetOne(port, kPressure, on); }
uint32_t SetSensors(uint32_t port, uint32_t on) { return SetOne(port, kSensors, on); }
uint32_t HasIt(uint32_t port) // pressure and sensors: every standard controller does
{
    if (!s_started) return kNotStarted;
    return port < kPorts ? 1 : kPadInvalid;
}
uint32_t Rumble(uint32_t port, uint32_t at)
{
    if (!s_started) return kNotStarted;
    if (port >= kPorts || !Memory_Usable(at, 8)) return kPadInvalid;
    if (g_options.rumble) g_options.rumble(int(port), g_memory[at] != 0, g_memory[at + 1]);
    return kOk;
}
} // namespace

void Pads_Start()
{
    AddLibrary({ { "sys_io", 0x1CF98800, LV2_CALL(Init) }, { "sys_io", 0x4D9B75D5, LV2_CALL(Finish) }, { "sys_io", 0x0D5F2C14, LV2_CALL(ClearBuffer) },
                 { "sys_io", 0x3AAAD464, LV2_CALL(Info) }, { "sys_io", 0xA703A51D, LV2_CALL(Info2) }, { "sys_io", 0xDBF4C59C, LV2_CALL(Capability) },
                 { "sys_io", 0x8B72CDA1, LV2_CALL(Data) }, { "sys_io", 0x6BC09C61, LV2_CALL(DataExtra) }, { "sys_io", 0x578E3C98, LV2_CALL(SetPort) },
                 { "sys_io", 0xF83F8182, LV2_CALL(SetPressure) }, { "sys_io", 0xBE5BE3BA, LV2_CALL(SetSensors) }, { "sys_io", 0x0E2DFAAD, LV2_CALL(HasIt) },
                 { "sys_io", 0x78200559, LV2_CALL(HasIt) }, { "sys_io", 0xF65544EE, LV2_CALL(Rumble) } });
}
} // namespace ps3::lv2
