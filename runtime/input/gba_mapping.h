// SPDX-License-Identifier: GPL-2.0-or-later
// The integrated GBA's buttons (Dolphin's "GBA (Integrated)" controller, GBAPadEmu): for a
// controller port holding a GBA (hw/si.cpp, hw/gba_core.h), which device inputs press its
// B / A / L / R / Select / Start and D-Pad. A port without its own mapping is played on its PC
// controller as a GBA would be (A, B, LB, RB, Back, Start, D-pad or left stick).
#pragma once

#include <cstdint>

struct ControllerKind;

// The GBA's controls (for the mapping window)
const ControllerKind& GbaPad_Kind();

// The GBA keys held on this port, in mGBA's bits (GBA_KEY_A = bit 0 ... GBA_KEY_L = bit 9)
uint16_t GbaPad_Keys(int port);
