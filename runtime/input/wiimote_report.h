// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Wii Remote HID reports: decoding what a real remote sends and building what it is sent.
// No device access here (that is input/wiimote_real.cpp), so tools/wiimote_test can check
// it without hardware. Layouts from WiiBrew's Wiimote pages, as Dolphin implements them.
#include <cstddef>
#include <cstdint>

namespace wiimote
{
constexpr uint16_t kVendor = 0x057E;               // Nintendo
constexpr uint16_t kProductOld = 0x0306;           // RVL-CNT-01 (also the DolphinBar)
constexpr uint16_t kProductTR = 0x0330;            // RVL-CNT-01-TR (MotionPlus inside)

// output reports
enum : uint8_t
{
    OUT_RUMBLE = 0x10, OUT_LEDS = 0x11, OUT_REPORT_MODE = 0x12, OUT_IR_PIXEL_CLOCK = 0x13,
    OUT_STATUS_REQUEST = 0x15, OUT_WRITE_MEMORY = 0x16, OUT_READ_MEMORY = 0x17, OUT_IR_LOGIC = 0x1A,
};
// input reports
enum : uint8_t
{
    IN_STATUS = 0x20, IN_READ_DATA = 0x21, IN_ACK = 0x22,
    IN_CORE = 0x30, IN_CORE_ACC = 0x31, IN_CORE_ACC_IR12 = 0x33, IN_CORE_ACC_IR10_EXT6 = 0x37,
};
// address spaces of the memory reports
enum : uint8_t { SPACE_EEPROM = 0x00, SPACE_REGISTER = 0x04 };

enum class Ext : uint8_t { None, Nunchuk, Classic, Other };

struct Calibration
{
    uint16_t zero[3] = { 512, 512, 512 };   // 10-bit counts at 0 g
    uint16_t one[3] = { 616, 616, 616 };    // 10-bit counts at +1 g
};

struct NunchukCalibration
{
    uint16_t zero[3] = { 512, 512, 512 };
    uint16_t one[3] = { 716, 716, 716 };
    uint8_t stickMin[2] = { 30, 30 }, stickMax[2] = { 225, 225 }, stickCenter[2] = { 128, 128 };
};

struct IrDot
{
    uint16_t x = 0x3FF, y = 0x3FF;   // camera counts (1024 x 768); 0x3FF = not seen
    bool Valid() const { return x != 0x3FF && y != 0x3FF; }
};

// One decoded sample.
struct Sample
{
    uint16_t buttons = 0;      // WPAD button bits (the remote's own layout: see Buttons)
    uint16_t acc[3] = {};      // 10-bit
    IrDot ir[4];
    bool hasExtData = false;
    uint8_t ext[6] = {};       // extension bytes (unencrypted)
};

// Core buttons of any data report (bytes 1-2): the remote sends them in WPAD's bit order.
uint16_t Buttons(const uint8_t* report);
// Decodes a data report (0x30-0x37 the engine asks for). false for other reports.
bool ParseData(const uint8_t* report, size_t len, Sample& out);
// Status report (0x20): whether an extension is plugged in, battery level 0-255.
bool ParseStatus(const uint8_t* report, size_t len, bool& extension, uint8_t& battery);

// Calibration: the remote's EEPROM at 0x16 (10 bytes), the Nunchuk's registers at
// 0xA40020 (16 bytes).
Calibration ParseCalibration(const uint8_t* eeprom16);
NunchukCalibration ParseNunchukCalibration(const uint8_t* reg16);
// Extension ID (registers 0xA400FA, 6 bytes).
Ext ParseExtensionId(const uint8_t* id6);

// Builds an output report into out (22 bytes is enough); returns its length. `rumble`
// goes into every report (bit 0 of byte 1), as the remote requires.
size_t BuildLeds(uint8_t* out, int player, bool rumble);   // player 0-3
size_t BuildRumble(uint8_t* out, bool rumble);
size_t BuildReportMode(uint8_t* out, uint8_t mode, bool rumble);   // continuous reporting
size_t BuildStatusRequest(uint8_t* out, bool rumble);
size_t BuildEnable(uint8_t* out, uint8_t report, bool on, bool rumble);   // 0x13 / 0x1A
size_t BuildWrite(uint8_t* out, uint8_t space, uint32_t addr, const uint8_t* data, uint8_t size, bool rumble);
size_t BuildRead(uint8_t* out, uint8_t space, uint32_t addr, uint16_t size, bool rumble);

// Converts to WPAD's units: acceleration in counts of the engine's gravity unit (`g`
// counts per 1 g, centred on 0), the Nunchuk stick to -100..100.
void ToWpadAcc(const uint16_t raw[3], const uint16_t zero[3], const uint16_t one[3], int g, int16_t out[3]);
void NunchukAcc(const uint8_t ext[6], uint16_t out[3]);   // 10-bit from the extension bytes
void NunchukStick(const uint8_t ext[6], const NunchukCalibration& cal, int8_t out[2]);
uint16_t NunchukButtons(const uint8_t ext[6]);   // WPAD Z/C bits
}   // namespace wiimote
