// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What melonDS's console part asks of the program around it (melonds/Platform.h), answered for
// RecompArch: threads, messages, and a game's save. It gets no files, no network, no camera and no
// microphone: those are answered "there is none".
#include <cstdint>

class NdsPlatformEvents   // what a console tells its owner; passed to melonDS as "userdata"
{
public:
    virtual ~NdsPlatformEvents() = default;
    virtual void SaveChanged() = 0;             // the game wrote to its save memory
    virtual void SwitchedOff(const char* why) = 0;   // the console stopped by itself
};

// Messages of every console in the program (melonDS doesn't say which console one comes from).
// level: 1 information, 2 warning, 3 error. Thread-safe; nullptr: none are kept
using NdsLogFn = void (*)(int level, const char* text);
void NdsPlatform_SetLog(NdsLogFn log);
