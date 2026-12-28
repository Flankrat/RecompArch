// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

#include "vita/cpu/vita_code.h"

namespace vita
{
// Vita_Run (cpu/vita_code.h). False: the program touched GuardedAddress(), where it has no memory, and can't go on
bool RunGuarded(VitaCpu& cpu, uint32_t stop, bool& arrived);
uint32_t GuardedAddress();
void GuardOver();           // after an exception went through RunGuarded
// While one of these lives, a fault is ours, not the program's: around the system's functions
class GuardPause
{
public:
    GuardPause();
    ~GuardPause();
    GuardPause(const GuardPause&) = delete;
    GuardPause& operator=(const GuardPause&) = delete;

private:
    bool m_was;
};
}   // namespace vita
