// SPDX-License-Identifier: GPL-3.0-or-later
// Wii Remote report decoding and building. See wiimote_report.h.
#include "wiimote_report.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace wiimote
{
uint16_t Buttons(const uint8_t* r)
{
    // byte 1: left, right, down, up, plus; byte 2: two, one, B, A, minus, home (bit 7).
    // WPAD uses the same bits (byte 1 low, byte 2 high); bits 5-6 of each byte carry
    // accelerometer LSBs and are masked off.
    return (uint16_t)((r[1] & 0x1F) | ((r[2] & 0x9F) << 8));
}

static void ParseAcc(const uint8_t* r, uint16_t acc[3])
{
    // 8 high bits in bytes 3-5; X has 2 LSBs in byte 1 bits 5-6, Y and Z one each in
    // byte 2 bits 5 and 6 (their lowest bit is always 0)
    acc[0] = (uint16_t)((r[3] << 2) | ((r[1] >> 5) & 3));
    acc[1] = (uint16_t)((r[4] << 2) | ((r[2] >> 4) & 2));
    acc[2] = (uint16_t)((r[5] << 2) | ((r[2] >> 5) & 2));
}

// Basic IR (10 bytes): two 5-byte groups of two dots each
static void ParseIr10(const uint8_t* p, IrDot dots[4])
{
    for (int g = 0; g < 2; g++)
    {
        const uint8_t* q = p + g * 5;
        dots[g * 2].x = (uint16_t)(q[0] | ((q[2] >> 4) & 3) << 8);
        dots[g * 2].y = (uint16_t)(q[1] | ((q[2] >> 6) & 3) << 8);
        dots[g * 2 + 1].x = (uint16_t)(q[3] | (q[2] & 3) << 8);
        dots[g * 2 + 1].y = (uint16_t)(q[4] | ((q[2] >> 2) & 3) << 8);
    }
}

// Extended IR (12 bytes): 3 bytes per dot, with a size the engine ignores
static void ParseIr12(const uint8_t* p, IrDot dots[4])
{
    for (int i = 0; i < 4; i++)
    {
        const uint8_t* q = p + i * 3;
        dots[i].x = (uint16_t)(q[0] | ((q[2] >> 4) & 3) << 8);
        dots[i].y = (uint16_t)(q[1] | ((q[2] >> 6) & 3) << 8);
    }
}

bool ParseData(const uint8_t* r, size_t len, Sample& out)
{
    if (len < 3) return false;
    out = Sample{};
    out.buttons = Buttons(r);
    switch (r[0])
    {
    case IN_CORE:
        return true;
    case IN_CORE_ACC:
        if (len < 6) return false;
        ParseAcc(r, out.acc);
        return true;
    case IN_CORE_ACC_IR12:
        if (len < 18) return false;
        ParseAcc(r, out.acc);
        ParseIr12(r + 6, out.ir);
        return true;
    case IN_CORE_ACC_IR10_EXT6:
        if (len < 22) return false;
        ParseAcc(r, out.acc);
        ParseIr10(r + 6, out.ir);
        memcpy(out.ext, r + 16, 6);
        out.hasExtData = true;
        return true;
    default:
        return false;
    }
}

bool ParseStatus(const uint8_t* r, size_t len, bool& extension, uint8_t& battery)
{
    if (len < 7 || r[0] != IN_STATUS) return false;
    extension = (r[3] & 0x02) != 0;   // flags: bit 1 = extension connected
    battery = r[6];
    return true;
}

Calibration ParseCalibration(const uint8_t* e)
{
    // X0 Y0 Z0, then their 2 LSBs packed (X bits 5-4, Y 3-2, Z 1-0); the same for +1 g
    Calibration c;
    for (int i = 0; i < 3; i++)
    {
        c.zero[i] = (uint16_t)((e[i] << 2) | ((e[3] >> (4 - 2 * i)) & 3));
        c.one[i] = (uint16_t)((e[4 + i] << 2) | ((e[7] >> (4 - 2 * i)) & 3));
    }
    // a blank or broken EEPROM would divide by zero later: keep the usual values
    for (int i = 0; i < 3; i++)
        if (c.one[i] <= c.zero[i] + 10)
        {
            c = Calibration{};
            break;
        }
    return c;
}

NunchukCalibration ParseNunchukCalibration(const uint8_t* r)
{
    // 0-2: 0 g (8 high bits), 3: LSBs, 4-6: +1 g, 7: LSBs, 8-10: stick X max/min/centre,
    // 11-13: stick Y max/min/centre, 14-15: checksum
    NunchukCalibration c;
    for (int i = 0; i < 3; i++)
    {
        c.zero[i] = (uint16_t)((r[i] << 2) | ((r[3] >> (4 - 2 * i)) & 3));
        c.one[i] = (uint16_t)((r[4 + i] << 2) | ((r[7] >> (4 - 2 * i)) & 3));
    }
    c.stickMax[0] = r[8]; c.stickMin[0] = r[9]; c.stickCenter[0] = r[10];
    c.stickMax[1] = r[11]; c.stickMin[1] = r[12]; c.stickCenter[1] = r[13];
    bool sane = true;
    for (int i = 0; i < 3; i++) sane &= c.one[i] > c.zero[i] + 10;
    for (int i = 0; i < 2; i++) sane &= c.stickMax[i] > c.stickCenter[i] + 10 && c.stickCenter[i] > c.stickMin[i] + 10;
    return sane ? c : NunchukCalibration{};
}

Ext ParseExtensionId(const uint8_t* id)
{
    // the last 2 bytes tell the type; bytes 2-3 are A4 20 for controller extensions
    if (id[2] != 0xA4 || id[3] != 0x20) return id[0] == 0xFF ? Ext::None : Ext::Other;
    if (id[4] == 0x00 && id[5] == 0x00) return Ext::Nunchuk;
    if (id[4] == 0x01 && id[5] == 0x01) return Ext::Classic;
    return Ext::Other;
}

size_t BuildLeds(uint8_t* o, int player, bool rumble)
{
    o[0] = OUT_LEDS;
    o[1] = (uint8_t)((0x10 << (player & 3)) | (rumble ? 1 : 0));
    return 2;
}

size_t BuildRumble(uint8_t* o, bool rumble)
{
    o[0] = OUT_RUMBLE;
    o[1] = rumble ? 1 : 0;
    return 2;
}

size_t BuildReportMode(uint8_t* o, uint8_t mode, bool rumble)
{
    o[0] = OUT_REPORT_MODE;
    o[1] = (uint8_t)(0x04 | (rumble ? 1 : 0));   // bit 2: report continuously
    o[2] = mode;
    return 3;
}

size_t BuildStatusRequest(uint8_t* o, bool rumble)
{
    o[0] = OUT_STATUS_REQUEST;
    o[1] = rumble ? 1 : 0;
    return 2;
}

size_t BuildEnable(uint8_t* o, uint8_t report, bool on, bool rumble)
{
    o[0] = report;
    o[1] = (uint8_t)((on ? 0x04 : 0) | (rumble ? 1 : 0));
    return 2;
}

size_t BuildWrite(uint8_t* o, uint8_t space, uint32_t addr, const uint8_t* data, uint8_t size, bool rumble)
{
    size = std::min<uint8_t>(size, 16);
    memset(o, 0, 22);
    o[0] = OUT_WRITE_MEMORY;
    o[1] = (uint8_t)(space | (rumble ? 1 : 0));
    o[2] = (uint8_t)(addr >> 16);
    o[3] = (uint8_t)(addr >> 8);
    o[4] = (uint8_t)addr;
    o[5] = size;
    memcpy(o + 6, data, size);
    return 22;
}

size_t BuildRead(uint8_t* o, uint8_t space, uint32_t addr, uint16_t size, bool rumble)
{
    o[0] = OUT_READ_MEMORY;
    o[1] = (uint8_t)(space | (rumble ? 1 : 0));
    o[2] = (uint8_t)(addr >> 16);
    o[3] = (uint8_t)(addr >> 8);
    o[4] = (uint8_t)addr;
    o[5] = (uint8_t)(size >> 8);
    o[6] = (uint8_t)size;
    return 7;
}

void ToWpadAcc(const uint16_t raw[3], const uint16_t zero[3], const uint16_t one[3], int g, int16_t out[3])
{
    for (int i = 0; i < 3; i++)
    {
        int span = std::max(1, (int)one[i] - (int)zero[i]);
        int v = (int)std::lround(((int)raw[i] - (int)zero[i]) * (double)g / span);
        out[i] = (int16_t)std::clamp(v, -511, 511);
    }
}

void NunchukAcc(const uint8_t e[6], uint16_t out[3])
{
    // bytes 2-4: 8 high bits; byte 5: Z bits 7-6, Y 5-4, X 3-2 LSBs
    out[0] = (uint16_t)((e[2] << 2) | ((e[5] >> 2) & 3));
    out[1] = (uint16_t)((e[3] << 2) | ((e[5] >> 4) & 3));
    out[2] = (uint16_t)((e[4] << 2) | ((e[5] >> 6) & 3));
}

void NunchukStick(const uint8_t e[6], const NunchukCalibration& c, int8_t out[2])
{
    for (int i = 0; i < 2; i++)
    {
        int v = (int)e[i] - c.stickCenter[i];
        int half = v >= 0 ? (int)c.stickMax[i] - c.stickCenter[i] : (int)c.stickCenter[i] - c.stickMin[i];
        int s = (int)std::lround(v * 100.0 / std::max(1, half));
        out[i] = (int8_t)std::clamp(s, -100, 100);
    }
}

uint16_t NunchukButtons(const uint8_t e[6])
{
    // byte 5 bit 0 = Z, bit 1 = C, 0 when pressed
    uint16_t b = 0;
    if (!(e[5] & 1)) b |= 0x2000;   // WPAD_BUTTON_Z
    if (!(e[5] & 2)) b |= 0x4000;   // WPAD_BUTTON_C
    return b;
}
}   // namespace wiimote
