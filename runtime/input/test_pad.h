// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Test pads for the console families' controllers (family/family_host.cpp RaHost.pad): instead
// of what the controllers do, port 1 holds a fixed state or follows a timeline, so a test run
// can drive a game through its menus with nobody at the controls. Not for players.
//
//   RECOMP_TEST_PAD="<buttons hex>:<lx>:<ly>:<lt>"   port 1 holds this; the other ports are
//                                                    empty; the rumble the game sends back is
//                                                    logged ("test pad: port 1 rumble <low> <high>")
//   RECOMP_TEST_PAD_SCRIPT=<file>                    port 1 follows a timeline: each line
//                                                    "<ms> <buttons hex> [<lx> <ly> <lt>]" sets it
//                                                    from that many milliseconds after the game
//                                                    started until the next line ("0 0" releases
//                                                    all; blank lines and "#" comments skipped;
//                                                    "<ms> -" unplugs the controller until the next line)
//
//   RECOMP_TEST_PAD_SCRIPT2=<file>                   the same for port 2 (a second player)
//   RECOMP_TEST_PAD_LIVE=<file>                      ports 1 and 2 play the lines added to the file
//                                                    while the game runs, each held for its time:
//                                                    "<port> <hold ms> <buttons hex> [<lx> <ly> <lt>
//                                                    <rx> <ry> <rt>]" (test_pad.cpp LivePad)
//
//   RECOMP_TEST_POINTER_SCRIPT=<file>                the pointer on the game's picture (RaHost.pointer: a
//                                                    mouse, a finger) follows a timeline: each line
//                                                    "<ms> <x> <y> <buttons>", x and y 0..1 across the
//                                                    picture (y down), buttons 1 pressed, 0 only there;
//                                                    "<ms> -" takes it away
//
// XInput button bits: 0x10 Start, 0x1000 A, 0x2000 B. The names the pad bridge had before it
// was retired (RECOMP_BRIDGE_TEST, RECOMP_BRIDGE_SCRIPT; batch 8 of the Xbox cores plan, Dec
// 2026) are read too, so existing test scripts keep working. (Not RECOMP_PAD_SCRIPT: that name
// is xboxrecomp's own.)
#include "input/xbox_mapping.h"

// Port's test state into state; false: no test pad, the controllers count
bool TestPad_Read(int port, XboxPadState& state);
// Whether a fixed test pad is in use (its rumble is logged, no motor is driven)
bool TestPad_Fixed();
// A script's timeline starts now (called when the game starts; the first read starts it too)
void TestPad_Start();
// The scripted pointer: whether there is a script, and where it is now (false: nowhere)
bool TestPointer_Scripted();
bool TestPointer_Read(float& x, float& y, uint32_t& buttons);
