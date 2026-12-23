// SPDX-License-Identifier: GPL-3.0-or-later
// Screen layouts and touch (runtime/family/screens.h): checks by numbers, then rules that must
// hold for every console, layout, turn and area size.
#include "family/screens.h"

#include <cmath>
#include <cstdio>
#include <string>

namespace
{
int s_failures = 0;
void Check(bool ok, const std::string& what)
{
    if (ok) return;
    std::printf("FAIL: %s\n", what.c_str());
    s_failures++;
}
bool Near(float a, float b) { return std::fabs(a - b) < 0.01f; }
bool Is(const ScreenRect& r, float x, float y, float w, float h, int turn = 0)
{
    return Near(r.x, x) && Near(r.y, y) && Near(r.w, w) && Near(r.h, h) && r.turn == turn;
}
const std::vector<ScreenDesc> kDs = { { 256, 192, false }, { 256, 192, true } };
const std::vector<ScreenDesc> k3ds = { { 400, 240, false }, { 320, 240, true } };
const std::vector<ScreenDesc> kWiiU = { { 1280, 720, false }, { 854, 480, true } };

ScreenOptions With(ScreenLayout l, int main = 0)
{
    ScreenOptions o;
    o.layout = l;
    o.main = main;
    return o;
}

void ByNumbers()
{
    auto r = Screens_Layout(kDs, 1024, 768, With(ScreenLayout::Stacked));
    Check(Is(r[0], 256, 0, 512, 384) && Is(r[1], 256, 384, 512, 384), "DS stacked: top over bottom, twice the size");
    ScreenOptions o = With(ScreenLayout::Stacked);
    o.gap = 64;
    r = Screens_Layout(kDs, 1024, 896, o);
    Check(Is(r[0], 256, 0, 512, 384) && Is(r[1], 256, 512, 512, 384), "the gap grows with the picture");
    r = Screens_Layout(k3ds, 1440, 480, With(ScreenLayout::SideBySide));
    Check(Is(r[0], 0, 0, 800, 480) && Is(r[1], 800, 0, 640, 480), "3DS side by side: one scale, two widths");
    r = Screens_Layout(kDs, 1000, 1000, With(ScreenLayout::OneOnly, 1));
    Check(r[0].w == 0 && Is(r[1], 0, 125, 1000, 750), "one screen only: the chosen one");
    r = Screens_Layout(kWiiU, 1600, 900, With(ScreenLayout::OneLarge));
    Check(Is(r[0], 0, 112.5f, 1200, 675) && Near(r[1].w, 400) && Near(r[1].x, 1200) && Near(r[1].y + r[1].h, 900),
          "one large: three quarters, the small one in the lower right");
    r = Screens_Layout(kWiiU, 800, 900, With(ScreenLayout::OneLarge));
    Check(r[1].y > 674 && Near(r[1].x + r[1].w, 800), "one large in a tall area: the small one below, on the right");
    r = Screens_Layout(kWiiU, 1280, 720, With(ScreenLayout::PictureInPicture));
    Check(Is(r[0], 0, 0, 1280, 720) && Near(r[1].x + r[1].w, 1280) && Near(r[1].y + r[1].h, 720) && Near(r[1].h, 239.81f),
          "picture in picture: a third of the area in the corner");
    o = With(ScreenLayout::Stacked);
    o.whole = true;
    r = Screens_Layout(kDs, 800, 800, o);
    Check(Is(r[0], 144, 16, 512, 384), "whole-number scaling: 2x, not 2.08x");
    r = Screens_Layout(kDs, 200, 200, o);
    Check(r[0].w > 0 && r[0].w < 256, "whole-number scaling: below 1x it still fits");
}

void Automatic()
{
    auto r = Screens_Layout(kDs, 1080, 2400, {});
    Check(r[0].y < r[1].y && Near(r[0].x, r[1].x), "a phone upright: stacked, touch at the bottom");
    r = Screens_Layout(kDs, 1920, 1080, {});
    Check(r[0].x < r[1].x && Near(r[0].w, r[1].w), "a monitor: the DS side by side");
    r = Screens_Layout(kWiiU, 1920, 1080, {});
    Check(r[0].w > 2 * r[1].w && r[1].w > 0, "a monitor: the TV large, the GamePad small");
    auto off = kWiiU;
    off[1].visible = false;
    r = Screens_Layout(off, 1920, 1080, {});
    Check(Is(r[0], 0, 0, 1920, 1080) && r[1].w == 0, "a screen that is off leaves its place to the other");
    r = Screens_Layout(off, 1920, 1080, With(ScreenLayout::OneLarge));
    Check(Is(r[0], 0, 0, 1920, 1080), "one large with nothing beside it takes the whole area");
    off = kWiiU;
    off[0].visible = false;
    r = Screens_Layout(off, 1920, 1080, With(ScreenLayout::OneOnly, 0));
    Check(r[0].w == 0 && r[1].w > 0, "the chosen screen is off: the other is shown, never nothing");
}

void Turned()
{
    // A DS turned a quarter clockwise: the top screen is on the right
    ScreenOptions o = With(ScreenLayout::Stacked);
    o.turn = 1;
    auto r = Screens_Layout(kDs, 384, 256, o);
    Check(Is(r[1], 0, 0, 192, 256, 1) && Is(r[0], 192, 0, 192, 256, 1), "turned clockwise: the top screen on the right");
    o.turn = 3;
    r = Screens_Layout(kDs, 384, 256, o);
    Check(Is(r[0], 0, 0, 192, 256, 3), "turned the other way: the top screen on the left");
    o.turn = 2;
    r = Screens_Layout(kDs, 256, 384, o);
    Check(Is(r[1], 0, 0, 256, 192, 2) && Is(r[0], 0, 192, 256, 192, 2), "upside down: the top screen below");
    o = With(ScreenLayout::SideBySide);
    o.turn = 2;
    r = Screens_Layout(kDs, 512, 192, o);
    Check(r[1].x < r[0].x, "side by side, upside down: the first screen on the right");
    o.turn = 3;
    r = Screens_Layout(kDs, 192, 512, o);
    Check(r[1].y < r[0].y, "side by side, turned left: the first screen below");
    o = With(ScreenLayout::Stacked);
    // the touch screen's own top left corner is its upper right one when turned clockwise
    o.turn = 1;
    r = Screens_Layout(kDs, 384, 256, o);
    ScreenHit h = Screens_Hit(kDs, r, o, 191, 1);
    Check(h.screen == 1 && Near(h.x, 1) && Near(h.y, 1), "touch on a turned screen");
}

void Touch()
{
    const ScreenOptions o = With(ScreenLayout::Stacked);
    const auto r = Screens_Layout(kDs, 512, 768, o);
    ScreenHit h = Screens_Hit(kDs, r, o, 256, 576);
    Check(h.screen == 1 && Near(h.x, 128) && Near(h.y, 96), "the middle of the touch screen");
    Check(Screens_Hit(kDs, r, o, 256, 100).screen == -1, "the top screen has no touch");
    Check(Screens_Hit(kDs, r, o, -5, 576).screen == -1 && Screens_Hit(kDs, r, o, 512, 576).screen == -1, "beside the screen: none");
    h = Screens_Hold(kDs, r, 1, 900, 100);
    Check(h.screen == 1 && Near(h.x, 256) && Near(h.y, 0), "a drag that leaves the screen is held at its edge");
    Check(Screens_Hold(kDs, r, 7, 0, 0).screen == -1 && Screens_Hold(kDs, r, -1, 0, 0).screen == -1, "no such screen");
    // the GamePad small over the TV, and the other way round
    ScreenOptions p = With(ScreenLayout::PictureInPicture);
    auto q = Screens_Layout(kWiiU, 1280, 720, p);
    Check(Screens_Hit(kWiiU, q, p, 1200, 700).screen == 1, "picture in picture: the small one is on top");
    p.main = 1;
    q = Screens_Layout(kWiiU, 1280, 720, p);
    Check(Screens_Hit(kWiiU, q, p, 1200, 700).screen == -1, "a small screen without touch covers the large one");
    Check(Screens_Hit(kWiiU, q, p, 300, 300).screen == 1, "beside it the large one answers");
    // a chosen screen that doesn't exist or isn't shown: drawing and touching agree on another one
    for (const int none : { 5, 2, -1 })
    {
        p.main = none;
        q = Screens_Layout(kWiiU, 1280, 720, p);
        Check(Screens_Hit(kWiiU, q, p, 1200, 700).screen == 1, "picture in picture, no main screen " + std::to_string(none) + ": the small one answers");
    }
    std::vector<ScreenDesc> three = kWiiU;
    three.push_back({ 320, 240, true });
    three[2].visible = false;
    three.insert(three.begin(), three[2]);     // (off, TV, GamePad, off)
    p.main = 0;
    q = Screens_Layout(three, 1280, 720, p);
    Check(q[0].w == 0 && q[1].w > q[2].w && Screens_Hit(three, q, p, 1200, 700).screen == 2, "the main screen is off: likewise");
}

// Whatever is chosen: inside the area, never over each other (but for picture in picture), the
// right shape, and a point goes to the screen and back to itself
void Always()
{
    const std::vector<ScreenDesc>* consoles[] = { &kDs, &k3ds, &kWiiU };
    const float areas[][2] = { { 1920, 1080 }, { 1080, 2400 }, { 500, 500 }, { 3440, 1440 }, { 320, 200 }, { 90, 1200 } };
    int n = 0;
    for (auto* c : consoles)
        for (auto& a : areas)
            for (int l = 0; l <= (int)ScreenLayout::OneOnly; l++)
                for (int k = 0; k < 4 * 4 * 2 * 2; k++)
                {
                    ScreenOptions o = With((ScreenLayout)l, k & 1);
                    o.whole = k & 2;
                    o.turn = k >> 2 & 3;
                    o.corner = (ScreenCorner)(k >> 4 & 3);
                    o.gap = 20;
                    const auto r = Screens_Layout(*c, a[0], a[1], o);
                    bool inside = true, shape = true, back = true, held = true;
                    for (size_t i = 0; i < r.size(); i++)
                    {
                        if (r[i].w <= 0) continue;
                        inside &= r[i].x > -0.01f && r[i].y > -0.01f && r[i].x + r[i].w < a[0] + 0.01f && r[i].y + r[i].h < a[1] + 0.01f;
                        const float w = r[i].turn & 1 ? r[i].h : r[i].w, h = r[i].turn & 1 ? r[i].w : r[i].h;
                        shape &= std::fabs(w / h - (*c)[i].width / (*c)[i].height) < 0.001f;
                        const ScreenHit t = Screens_Hold(*c, r, (int)i, r[i].x + r[i].w / 4, r[i].y + r[i].h / 8);
                        // a finger far outside, and one on the last pixel: never the width or height itself
                        for (int corner = 0; corner < 8; corner++)
                        {
                            const float out = corner & 4 ? 0 : 5000;
                            const ScreenHit e = Screens_Hold(*c, r, (int)i, corner & 1 ? r[i].x + r[i].w + out : r[i].x - out,
                                                             corner & 2 ? r[i].y + r[i].h + out : r[i].y - out);
                            held &= e.screen == (int)i && e.x >= 0 && e.x < (*c)[i].width && e.y >= 0 && e.y < (*c)[i].height;
                        }
                        const float u = t.x / (*c)[i].width, v = t.y / (*c)[i].height;
                        const float want[4][2] = { { .25f, .125f }, { .125f, .75f }, { .75f, .875f }, { .875f, .25f } };
                        back &= t.screen == (int)i && std::fabs(u - want[r[i].turn][0]) < 0.001f && std::fabs(v - want[r[i].turn][1]) < 0.001f;
                    }
                    const bool apart = l == (int)ScreenLayout::PictureInPicture || r[0].w == 0 || r[1].w == 0 ||
                                       r[0].x + r[0].w < r[1].x + 0.01f || r[1].x + r[1].w < r[0].x + 0.01f ||
                                       r[0].y + r[0].h < r[1].y + 0.01f || r[1].y + r[1].h < r[0].y + 0.01f;
                    const bool one = l != (int)ScreenLayout::OneOnly || (r[0].w > 0) != (r[1].w > 0);
                    Check(inside && shape && back && held && apart && one && (r[0].w > 0 || r[1].w > 0),
                          "always: layout " + std::to_string(l) + " options " + std::to_string(k) + " area " + std::to_string((int)a[0]) + (inside ? "" : " outside") +
                              (shape ? "" : " shape") + (back ? "" : " back") + (held ? "" : " edge") + (apart ? "" : " overlap") + (one ? "" : " count"));
                    n++;
                }
    Check(n == 6912, "every combination was tried");
    Check(Screens_Layout({}, 100, 100, {}).empty() && Screens_Layout(kDs, 0, 100, {})[0].w == 0, "nothing to show: nothing shown");
}
}  // namespace

int Screens_Test()
{
    ByNumbers();
    Automatic();
    Turned();
    Touch();
    Always();
    return s_failures;
}
