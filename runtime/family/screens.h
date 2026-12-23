// SPDX-License-Identifier: GPL-3.0-or-later
// Where a console's screens go in the game area, and which screen a finger or the mouse is on.
//
// The Nintendo DS, the 3DS and the Wii U show two pictures. The family (family.h) only says what
// its screens are; the host decides where they go, so every console has the same layouts, the
// same "swap screens" key and the same touch. This file is only that arithmetic: no window, no
// graphics. Screens_Layout gives each screen a rectangle, Screens_Hit goes the other way.
#pragma once
#include <cstdint>
#include <vector>

struct ScreenDesc
{
    float width = 0, height = 0;   // the console's own pixels (a higher internal resolution changes nothing here)
    bool touch = false;
    bool visible = true;           // false: the game has it off, or it shows a copy of screen 0
};

enum class ScreenLayout
{
    Automatic,       // stacked or side by side, whichever is larger for the area and the turn; or one large in
                     // a wide area when the screens' sizes differ a lot (a TV and a GamePad)
    Stacked,         // one above the other
    SideBySide,
    OneLarge,        // the main one as large as leaves a strip for the others beside (or below) it
    PictureInPicture,// the main one fills the area, the others small in a corner
    OneOnly,         // the main one
};

enum class ScreenCorner { TopLeft, TopRight, BottomLeft, BottomRight };

struct ScreenOptions
{
    ScreenLayout layout = ScreenLayout::Automatic;
    int main = 0;                  // which screen is the large or only one ("swap screens" changes it); if it
                                   // isn't shown or doesn't exist, the first one that is
    ScreenCorner corner = ScreenCorner::BottomRight;   // of the small ones (OneLarge: its row only)
    float gap = 0;                 // between stacked screens, in the console's pixels (the DS's hinge)
    int turn = 0;                  // quarter turns clockwise of the whole console (DS games held like a book)
    bool whole = false;            // only whole-number scaling, where at least 1x fits, on whole pixels
};

struct ScreenRect
{
    float x = 0, y = 0, w = 0, h = 0;   // in the area's pixels; w = 0: not shown
    int turn = 0;                       // the picture is drawn turned by this many quarters clockwise
};

struct ScreenHit
{
    int screen = -1;                    // -1: on none
    float x = 0, y = 0;                 // the console's pixels of that screen: 0 <= x < width, 0 <= y < height
};

// One rectangle per screen, inside the area. No screens or an empty area: nothing shown.
std::vector<ScreenRect> Screens_Layout(const std::vector<ScreenDesc>& screens, float areaW, float areaH,
                                       const ScreenOptions& options);

// Which touch screen lies at a point of the area (the one drawn on top where two overlap).
ScreenHit Screens_Hit(const std::vector<ScreenDesc>& screens, const std::vector<ScreenRect>& rects,
                      const ScreenOptions& options, float px, float py);

// The point as a place on one given screen, held at its edge when it lies outside: a drag that
// began on the screen stays on it, as a finger stopped by the console's frame. A place that is no number: none.
ScreenHit Screens_Hold(const std::vector<ScreenDesc>& screens, const std::vector<ScreenRect>& rects, int screen,
                       float px, float py);
