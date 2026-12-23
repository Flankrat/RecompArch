// SPDX-License-Identifier: GPL-3.0-or-later
// The keyboard part of sys_io, as a console with no keyboard plugged in: it starts, says none is connected, and reading
// gives no keys. Function numbers and structures from PSL1GHT's io/kb.h and sprx/libio (MIT, 44970be). PSL1GHT names no
// error numbers for the keyboard: the system's general "invalid" is used (unsettled).
#include "../lv2/lv2.h"

#include <cstring>

namespace ps3::lv2
{
namespace
{
constexpr uint32_t kPorts = 7, kKeyboards = 127; // MAX_KB_PORT_NUM, MAX_KEYBOARDS
constexpr uint16_t kRaw = 0x8000; // KB_RAWDAT: a key that has no letter
bool s_started = false;
uint32_t s_most = 0;
struct Setting
{
    uint32_t mode = 0, code = 0; // KbRmode, KbCodeType
} s_settings[kPorts];

uint32_t Init(uint32_t most)
{
    if (s_started) return kInvalid;
    if (most == 0 || most > kKeyboards) return kInvalid;
    s_started = true, s_most = most < kPorts ? most : kPorts;
    for (Setting& s : s_settings) s = {};
    return kOk;
}
uint32_t Finish()
{
    if (!s_started) return kInvalid;
    s_started = false;
    return kOk;
}
bool Port(uint32_t port) { return s_started && port < kPorts; }
uint32_t Info(uint32_t at) // KbInfo: max, connected, info, 127 times "connected or not"
{
    if (!s_started || !Memory_Usable(at, 12 + kKeyboards)) return kInvalid;
    std::memset(g_memory + at, 0, 12 + kKeyboards);
    Write<uint32_t>(at, s_most);
    return kOk;
}
uint32_t ReadKeys(uint32_t port, uint32_t at) // KbData: lights, modifier keys, how many keys, 62 keys
{
    if (!Port(port) || !Memory_Usable(at, 12 + 2 * 62)) return kInvalid;
    std::memset(g_memory + at, 0, 12 + 2 * 62);
    return kOk;
}
uint32_t SetMode(uint32_t port, uint32_t mode)
{
    if (!Port(port) || mode > 1) return kInvalid;
    s_settings[port].mode = mode;
    return kOk;
}
uint32_t SetCode(uint32_t port, uint32_t code)
{
    if (!Port(port) || code > 1) return kInvalid;
    s_settings[port].code = code;
    return kOk;
}
uint32_t Configuration(uint32_t port, uint32_t at) // KbConfig: the US layout (101), and what the program set
{
    if (!Port(port) || !Memory_Usable(at, 12)) return kInvalid;
    Write<uint32_t>(at, 0);
    Write<uint32_t>(at + 4, s_settings[port].mode);
    Write<uint32_t>(at + 8, s_settings[port].code);
    return kOk;
}
uint32_t Port_Only(uint32_t port) { return Port(port) ? kOk : kInvalid; } // lights, clearing what was typed
uint32_t Port_And(uint32_t port, uint32_t) { return Port(port) ? kOk : kInvalid; }
// A key's letter on the US layout (USB numbers): letters, digits, space, enter; shift (left or right) or caps lock for capitals.
// Anything else comes back as itself with kRaw. (The other layouts and the keys with signs: unsettled. The modifier keys and
// lights come as structures of one word each, which arrive as that word in the low half of the register: PSL1GHT's compiler
// and a plain powerpc64 gcc both pass them so.)
uint32_t Letter(uint32_t, uint32_t modifiers, uint32_t lights, uint32_t raw)
{
    raw &= 0xFFFF;
    const bool shift = modifiers & (1 << 1 | 1 << 5), caps = lights & (1 << 1);
    if (raw >= 0x04 && raw <= 0x1D) return uint32_t((shift != caps ? 'A' : 'a') + raw - 0x04);
    if (raw >= 0x1E && raw <= 0x26 && !shift) return uint32_t('1' + raw - 0x1E);
    if (raw == 0x27 && !shift) return '0';
    if (raw == 0x2C) return ' ';
    if (raw == 0x28) return '\n';
    return kRaw | raw;
}
} // namespace

void Keyboard_Start()
{
    s_started = false, s_most = 0; // a new program starts with the keyboard part not started
    AddLibrary({ { "sys_io", 0x433F6EC0, LV2_CALL(Init) }, { "sys_io", 0xBFCE3285, LV2_CALL(Finish) }, { "sys_io", 0xFF0A21B7, LV2_CALL(ReadKeys) },
                 { "sys_io", 0xDEEFDFA7, LV2_CALL(SetMode) }, { "sys_io", 0xA5F85E4D, LV2_CALL(SetCode) }, { "sys_io", 0x4AB1FA77, LV2_CALL(Letter) },
                 { "sys_io", 0x3F72C56E, LV2_CALL(Port_And) }, { "sys_io", 0x2F1774D5, LV2_CALL(Info) }, { "sys_io", 0x1F71ECBE, LV2_CALL(Configuration) },
                 { "sys_io", 0x2073B7F6, LV2_CALL(Port_Only) } });
}
} // namespace ps3::lv2
