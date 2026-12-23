// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Draws the console's scenes with the PC's graphics card (Vulkan), without a window: a scene's picture is brought to the card, drawn on, and put back into the
// program's memory, where the screen and the program look for it. Right after every scene, so the program can't tell the difference; not yet fast.
#include <functional>
#include <memory>
#include <string>

#include "../kernel/vita_gxm.h"

namespace vita
{
class VitaCard
{
public:
    VitaCard();
    ~VitaCard();
    VitaCard(const VitaCard&) = delete;
    VitaCard& operator=(const VitaCard&) = delete;

    bool Start(std::string& what);          // what: the card's name, or why there is none
    void Draw(const VitaMemory& memory, const VitaGraphics& graphics, const VitaGraphics::Scene& scene);
    std::function<void(const std::string&)> missing;        // told once about each thing it leaves out or can't do

private:
    struct Inside;
    std::unique_ptr<Inside> m;
};
}   // namespace vita
