// SPDX-License-Identifier: GPL-3.0-or-later
// Pad buttons standing in for voice commands (motion_voice.h). RecompArch's own code.
#include "motion/motion_voice.h"
#include "motion/motion_types.h"

namespace motion
{
RaVoiceWord VoiceButtons::Update(uint16_t buttons, bool racing, int32_t& ringStep)
{
    const uint16_t pressed = buttons & ~m_previous;
    m_previous = buttons;
    ringStep = (pressed & button::dpad_left) ? -1 : (pressed & button::dpad_right) ? 1 : 0;
    // One word a frame; when several buttons go down together the first in this list wins
    // (START before the others, so a pause is never lost).
    if (pressed & button::start) return racing ? RA_VOICE_PAUSE : RA_VOICE_START;
    if (racing) return RA_VOICE_NONE;   // (in a race only the pause word is used)
    if (pressed & button::a) return RA_VOICE_OK;
    if (pressed & button::b) return RA_VOICE_BACK;
    if (pressed & button::x) return RA_VOICE_NEXT;
    if (pressed & button::dpad_up) return RA_VOICE_UP;
    if (pressed & button::dpad_down) return RA_VOICE_DOWN;
    return RA_VOICE_NONE;
}

const char* VoiceWordText(RaVoiceWord word)
{
    switch (word)
    {
    case RA_VOICE_OK: return "ok";
    case RA_VOICE_BACK: return "back";
    case RA_VOICE_START: return "start";
    case RA_VOICE_PAUSE: return "pause";
    case RA_VOICE_UP: return "up";
    case RA_VOICE_DOWN: return "down";
    case RA_VOICE_NEXT: return "next";
    default: return "";
    }
}
}  // namespace motion
