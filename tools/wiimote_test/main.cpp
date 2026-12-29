// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_wiimote_test: checks the Wii Remote report decoding and building
// (runtime/input/wiimote_report.cpp) against hand-made reports, so real-remote support
// is tested without a remote; then which player each remote is (ports.cpp). Prints each
// check; exits 1 if any failed.
#include "input/wiimote_report.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace wiimote;

static int s_failed = 0;
static void Check(bool ok, const char* what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) s_failed++;
}

int PortsTest(void (*check)(bool, const char*));   // ports.cpp

int main()
{
    // core buttons: A (byte 2 bit 3) + Home (byte 2 bit 7) + Up (byte 1 bit 3), with
    // accelerometer LSBs set in bits 5-6 that must not leak into the buttons
    {
        uint8_t r[] = { 0x30, 0x08 | 0x60, 0x08 | 0x80 | 0x60 };
        Check(Buttons(r) == (0x0008 | 0x0800 | 0x8000), "buttons: Up + A + Home, LSB bits masked");
    }
    // report 0x37: accelerometer 10-bit, IR basic, Nunchuk bytes
    {
        uint8_t r[22] = {};
        r[0] = IN_CORE_ACC_IR10_EXT6;
        r[1] = 0x60;            // X LSBs = 3
        r[2] = 0x20 | 0x40;     // Y bit1, Z bit1
        r[3] = 0x80; r[4] = 0x81; r[5] = 0x99;
        // IR: dot0 (0x123, 0x2AB), dot1 (0x3FF, 0x3FF) = not seen
        r[6] = 0x23; r[7] = 0xAB; r[8] = (uint8_t)((2 << 6) | (1 << 4) | (3 << 2) | 3); r[9] = 0xFF; r[10] = 0xFF;
        // second group: nothing seen
        r[11] = 0xFF; r[12] = 0xFF; r[13] = 0xFF; r[14] = 0xFF; r[15] = 0xFF;
        // Nunchuk: stick (200, 60), acc hi (0x90, 0x80, 0xB0), byte 5: Z pressed (bit 0 = 0), C not
        r[16] = 200; r[17] = 60; r[18] = 0x90; r[19] = 0x80; r[20] = 0xB0; r[21] = 0x02;
        Sample s;
        bool ok = ParseData(r, sizeof(r), s);
        Check(ok, "0x37 parses");
        Check(s.acc[0] == ((0x80 << 2) | 3) && s.acc[1] == ((0x81 << 2) | 2) && s.acc[2] == ((0x99 << 2) | 2), "0x37 accelerometer 10-bit");
        Check(s.ir[0].x == 0x123 && s.ir[0].y == 0x2AB && s.ir[0].Valid(), "IR dot 0 position");
        Check(!s.ir[1].Valid() && !s.ir[2].Valid() && !s.ir[3].Valid(), "IR dots 1-3 not seen");
        Check(s.hasExtData && s.ext[0] == 200, "extension bytes kept");
        Check(NunchukButtons(s.ext) == 0x2000, "Nunchuk Z pressed, C not");
        NunchukCalibration nc;
        int8_t stick[2];
        NunchukStick(s.ext, nc, stick);
        Check(stick[0] > 70 && stick[1] < -60, "Nunchuk stick right/down scaled");
        uint16_t na[3];
        NunchukAcc(s.ext, na);
        Check(na[0] == (0x90 << 2) && na[2] == (0xB0 << 2), "Nunchuk acc 10-bit");
    }
    // status report: extension bit and battery
    {
        uint8_t r[7] = { IN_STATUS, 0, 0, 0x02 | 0x10, 0, 0, 0xC0 };
        bool ext = false;
        uint8_t bat = 0;
        Check(ParseStatus(r, sizeof(r), ext, bat) && ext && bat == 0xC0, "status: extension + battery");
    }
    // calibration from EEPROM bytes; a blank EEPROM falls back to the usual values
    {
        uint8_t e[10] = { 0x80, 0x80, 0x80, 0x15, 0x9A, 0x9A, 0x9A, 0x2A, 0, 0 };
        Calibration c = ParseCalibration(e);
        Check(c.zero[0] == ((0x80 << 2) | 1) && c.zero[1] == ((0x80 << 2) | 1) && c.zero[2] == ((0x80 << 2) | 1), "calibration zero");
        Check(c.one[0] == ((0x9A << 2) | 2) && c.one[2] == ((0x9A << 2) | 2), "calibration +1 g");
        uint8_t blank[10] = {};
        Calibration d = ParseCalibration(blank);
        Check(d.zero[0] == 512 && d.one[0] == 616, "blank EEPROM: defaults");
    }
    // acceleration to WPAD units: +1 g reads one gravity unit, 0 g reads 0
    {
        uint16_t zero[3] = { 512, 512, 512 }, one[3] = { 616, 616, 616 };
        uint16_t raw[3] = { 512, 616, 408 };
        int16_t out[3];
        ToWpadAcc(raw, zero, one, 100, out);
        Check(out[0] == 0 && out[1] == 100 && out[2] == -100, "acc to gravity units");
    }
    // extension IDs
    {
        uint8_t nun[6] = { 0, 0, 0xA4, 0x20, 0, 0 }, cc[6] = { 0, 0, 0xA4, 0x20, 1, 1 }, none[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
        Check(ParseExtensionId(nun) == Ext::Nunchuk && ParseExtensionId(cc) == Ext::Classic && ParseExtensionId(none) == Ext::None, "extension IDs");
    }
    // output reports
    {
        uint8_t o[22];
        Check(BuildLeds(o, 1, true) == 2 && o[0] == 0x11 && o[1] == 0x21, "LEDs: player 2 + rumble bit");
        Check(BuildReportMode(o, 0x37, false) == 3 && o[1] == 0x04 && o[2] == 0x37, "report mode continuous 0x37");
        uint8_t d[1] = { 0x55 };
        Check(BuildWrite(o, SPACE_REGISTER, 0xA400F0, d, 1, false) == 22 && o[1] == 0x04 && o[2] == 0xA4 && o[3] == 0x00 &&
                  o[4] == 0xF0 && o[5] == 1 && o[6] == 0x55,
              "write memory report");
        Check(BuildRead(o, SPACE_EEPROM, 0x16, 10, false) == 7 && o[4] == 0x16 && o[6] == 10, "read memory report");
    }
    PortsTest(Check);
    printf(s_failed ? "%d FAILED\n" : "ALL PASSED (0 failed)\n", s_failed);
    fflush(stdout);
    std::_Exit(s_failed ? 1 : 0);   // (the remotes' threads never end: nothing may be taken down under them)
}
