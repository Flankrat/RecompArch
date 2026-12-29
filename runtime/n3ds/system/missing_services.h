// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Services of the console's system that programs ask for and Azahar doesn't have under that name. A program that asks for
// a service that isn't there waits until somebody starts it, which is for ever here: a black screen. So they are there, and
// answer that they can't do it. Programs know that answer, and go another way or say so.
#include <functional>

namespace Core
{
class System;
}

namespace n3ds
{
// Once for every start of the console, after its own services are there and before the program runs. asked: called (on the
// console's thread, once for each start) when the program wants the video decoder
void AddMissingServices(Core::System& system, std::function<void()> asked);
}   // namespace n3ds
