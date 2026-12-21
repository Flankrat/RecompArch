// SPDX-License-Identifier: GPL-3.0-or-later
// Pad buttons that stand in for a Kinect game's menu voice commands (RecompArch's own code; the
// button-to-word table is the one Free Riders Recompiled found works through Sonic Free Riders'
// menus: START "start" (in a race "pause"), A "ok", B "back", X "next", D-pad up / down "up" /
// "down"; D-pad left / right turn ring menus instead, which also covers rings without words).
// "next" matters: a page with a Next button (Free Riders' gear parts page, the tutorial's steps)
// waits for that word and nothing else moves it on.
//
// Nothing here listens to a microphone: real voice input is a later, opt-in feature with the
// same privacy rules as the camera (off by default, an indicator while on).
#pragma once

#include "family/family.h"

#include <cstdint>

namespace motion
{
class VoiceButtons
{
public:
    // One frame: the word the newly pressed buttons say (RA_VOICE_NONE if none), and the ring
    // step (-1, 0, 1) in ringStep.
    RaVoiceWord Update(uint16_t buttons, bool racing, int32_t& ringStep);
    void Reset() { m_previous = 0; }

private:
    uint16_t m_previous = 0;
};

// The English word, for logs ("" for RA_VOICE_NONE). The game's own spelling is the hook's.
const char* VoiceWordText(RaVoiceWord word);
}  // namespace motion
