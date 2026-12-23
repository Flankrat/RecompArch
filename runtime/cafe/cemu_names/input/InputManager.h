// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// GX2 asks which GamePads there are: the first, always.
struct InputManager
{
    static InputManager& instance() { static InputManager manager; return manager; }
    const void* get_vpad_controller(size_t number) const { return number == 0 ? this : nullptr; }
};
