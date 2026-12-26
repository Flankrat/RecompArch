// SPDX-License-Identifier: GPL-3.0-or-later
// Screen layouts and touch (runtime/family/screens.h): checks by numbers, then rules that must
// hold for every console, layout, turn and area size.
#include "family/screens.h"
#include "family/screens_draw.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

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
    Check(Screens_Hit(kDs, r, o, 0, 384).screen == 1 && Screens_Hit(kDs, r, o, 511, 767).screen == 1 && Screens_Hit(kDs, r, o, 0, 383.9f).screen == -1,
          "the touch screen from its first pixel row to its last");
    Check(Screens_Hold(kDs, r, 1, NAN, 5).screen == -1 && Screens_Hold(kDs, r, 1, 5, NAN).screen == -1 && Screens_Hit(kDs, r, o, NAN, 500).screen == -1,
          "a place that is no number is nowhere");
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

float Shown(const std::vector<ScreenRect>& r)
{
    float a = 0;
    for (const ScreenRect& s : r) a += s.w * s.h;
    return a;
}

// Automatic: never smaller than the better of a stack and a row, however the console is held
void AutomaticTurned()
{
    const float areas[][2] = { { 1920, 1080 }, { 1080, 2400 }, { 1024, 768 }, { 500, 500 }, { 768, 1024 }, { 3440, 1440 } };
    for (auto* c : { &kDs, &k3ds })
        for (auto& a : areas)
            for (int turn = 0; turn < 4; turn++)
            {
                ScreenOptions o;
                o.turn = turn;
                const float got = Shown(Screens_Layout(*c, a[0], a[1], o));
                o.layout = ScreenLayout::Stacked;
                const float stacked = Shown(Screens_Layout(*c, a[0], a[1], o));
                o.layout = ScreenLayout::SideBySide;
                const float beside = Shown(Screens_Layout(*c, a[0], a[1], o));
                Check(got >= std::max(stacked, beside) * 0.999f, "automatic, turn " + std::to_string(turn) + ", " + std::to_string((int)a[0]) + "x" +
                          std::to_string((int)a[1]) + ": " + std::to_string(got) + " of " + std::to_string(std::max(stacked, beside)));
            }
    ScreenOptions o;
    o.turn = 1;
    const auto r = Screens_Layout(kDs, 1920, 1080, o);
    Check(Is(r[1], 150, 0, 810, 1080, 1) && Is(r[0], 960, 0, 810, 1080, 1), "a DS held like a book on a monitor: its pages side by side, full height");
    // where one large begins: a screen more than twice the other's area, whichever is the main one, in a wide area
    const auto large = [](float w, float h, int main, float areaW, float areaH) {
        const auto q = Screens_Layout({ { 200, 100, false }, { w, h, true } }, areaW, areaH, With(ScreenLayout::Automatic, main));
        return std::fabs(q[0].w / 200 - q[1].w / w) > 0.01f;
    };
    Check(!large(200, 190, 0, 1920, 1080) && large(200, 210, 0, 1920, 1080), "one large from twice the size on");
    Check(!large(150, 70, 0, 1920, 1080) && large(120, 60, 0, 1920, 1080) && large(120, 60, 1, 1920, 1080), "... and from half of it down");
    Check(!large(120, 60, 0, 1080, 1920), "... not in a tall area");
}

// Three and four screens: the small ones share the strip or the corner
void Several()
{
    const std::vector<ScreenDesc> four = { { 400, 200, false }, { 100, 100, true }, { 100, 50, true }, { 50, 100, true } };
    auto r = Screens_Layout(four, 1600, 600, With(ScreenLayout::OneLarge));
    Check(Is(r[0], 0, 0, 1200, 600), "one large, three small: the large one");
    Check(Is(r[1], 1300, 0, 200, 200) && Is(r[2], 1200, 200, 400, 200) && Is(r[3], 1350, 400, 100, 200), "... the strip in three equal parts");
    ScreenOptions o = With(ScreenLayout::OneLarge);
    o.corner = ScreenCorner::TopLeft;
    r = Screens_Layout(four, 600, 1600, o);
    Check(Is(r[0], 0, 450, 600, 300) && r[1].y >= 1200 && Near(r[1].x, 0) && Near(r[2].x, 200) && Near(r[3].x, 400), "a tall area: below it, from the left");
    o = With(ScreenLayout::PictureInPicture);
    for (const ScreenCorner c : { ScreenCorner::TopLeft, ScreenCorner::TopRight, ScreenCorner::BottomLeft, ScreenCorner::BottomRight })
    {
        o.corner = c;
        r = Screens_Layout(four, 1200, 600, o);
        const bool low = c == ScreenCorner::BottomLeft || c == ScreenCorner::BottomRight, far = c == ScreenCorner::TopRight || c == ScreenCorner::BottomRight;
        const float h[4] = { 0, 200, 200, 200 };
        float at = 0;
        for (int i = 1; i < 4; i++)
        {
            Check(Near(r[i].h, h[i]) && Near(r[i].x, far ? 1200 - r[i].w : 0) && Near(r[i].y, low ? 600 - at - h[i] : at), "picture in picture, corner " +
                      std::to_string((int)c) + ", small screen " + std::to_string(i));
            at += h[i];
            Check(Screens_Hit(four, r, o, r[i].x + r[i].w / 2, r[i].y + r[i].h / 2).screen == i, "... and it is touched there");
        }
    }
    r = Screens_Layout(four, 1300, 400, With(ScreenLayout::SideBySide));
    Check(Is(r[0], 0, 0, 800, 400) && Is(r[1], 800, 0, 200, 200) == false && Near(r[3].x + r[3].w, 1300), "four in a row at one scale");
    const std::vector<ScreenRect> two(r.begin(), r.begin() + 2);
    Check(Screens_Hit(four, two, With(ScreenLayout::SideBySide), 1290, 200).screen == -1, "fewer places than screens: no further than there are");
    // one large in an area that is wide, but narrower than the picture: the strip goes below
    r = Screens_Layout({ { 400, 100, false }, { 100, 100, true } }, 800, 600, With(ScreenLayout::OneLarge));
    Check(Near(r[0].w, 800) && r[1].y >= 449.9f, "a wide picture in a less wide area: the small one below");
    // the gap belongs to a stack only, and never pulls screens over each other
    o = With(ScreenLayout::SideBySide);
    o.gap = 50;
    r = Screens_Layout(kDs, 512, 192, o);
    Check(Is(r[0], 0, 0, 256, 192) && Is(r[1], 256, 0, 256, 192), "side by side without a gap");
    o = With(ScreenLayout::Stacked);
    o.gap = -50;
    r = Screens_Layout(kDs, 256, 384, o);
    Check(Is(r[0], 0, 0, 256, 192) && Is(r[1], 0, 192, 256, 192), "a gap below zero is none");
}

// Whole-number scaling: whole scale, whole corner, in every layout and turn
void Whole()
{
    int large = 0;
    for (auto* c : { &kDs, &k3ds, &kWiiU })
        for (auto [w, h] : { std::pair{ 1921.0f, 1081.0f }, { 1366.0f, 767.0f }, { 1079.0f, 2401.0f }, { 2561.0f, 1441.0f } })
            for (int l = 0; l <= (int)ScreenLayout::OneOnly; l++)
                for (int k = 0; k < 16; k++)
                {
                    ScreenOptions o = With((ScreenLayout)l, 0);
                    o.whole = true;
                    o.turn = k & 3;
                    o.corner = (ScreenCorner)(k >> 2);
                    const auto r = Screens_Layout(*c, w, h, o);
                    for (size_t i = 0; i < r.size(); i++)
                    {
                        const float scale = r[i].w / (r[i].turn & 1 ? (*c)[i].height : (*c)[i].width);
                        if (scale < 1) continue;
                        large++;
                        Check(scale == std::floor(scale) && r[i].x == std::floor(r[i].x) && r[i].y == std::floor(r[i].y),
                              "whole numbers: layout " + std::to_string(l) + " options " + std::to_string(k) + " screen " + std::to_string(i));
                    }
                }
    Check(large > 1000, "whole numbers: most fit");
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

// ---- the player's choice, and the screens drawn into one picture (screens_draw.h)
void Modes()
{
    Check(Screens_ModeOf("windows") == ScreensMode::Windows && Screens_ModeOf("gamepad") == ScreensMode::SecondOnly && Screens_ModeOf("auto") == ScreensMode::Automatic &&
              Screens_ModeOf("") == ScreensMode::Automatic && Screens_ModeOf("nonsense") == ScreensMode::Automatic, "a setting's text");
    using M = ScreensMode;
    Check(Screens_Resolve(M::Automatic, false, false, 2) == M::Windows && Screens_Resolve(M::Automatic, false, false, 3) == M::Windows, "automatic: two monitors, two windows");
    Check(Screens_Resolve(M::Automatic, false, false, 1) == M::Beside && Screens_Resolve(M::Automatic, false, false, 0) == M::Beside, "automatic: one monitor, beside");
    Check(Screens_Resolve(M::Automatic, false, true, 2) == M::Beside, "a hidden run saves both in its picture");
    Check(Screens_Resolve(M::Automatic, true, false, 1) == M::MainOnly && Screens_Resolve(M::Windows, true, false, 1) == M::MainOnly, "a phone: one at a time");
    Check(Screens_Resolve(M::Windows, false, false, 1) == M::Windows && Screens_Resolve(M::Corner, true, false, 1) == M::Corner, "a choice stays");
}
ScreenPicture Filled(uint32_t width, uint32_t height, uint8_t blue, uint8_t green, uint8_t red)
{
    ScreenPicture p{ width, height, {} };
    for (uint32_t i = 0; i < width * height; i++) p.pixels.insert(p.pixels.end(), { blue, green, red, 0xFF });
    return p;
}
void Together()
{
    const std::vector<ScreenPicture> both = { Filled(1280, 720, 1, 2, 3), Filled(854, 480, 30, 20, 10) };
    std::vector<uint8_t> out;
    uint32_t width = 0;
    const auto is = [&](uint32_t x, uint32_t y, int blue) { return out[((size_t)y * width + x) * 4] == blue; };
    auto p = Screens_Plan(ScreensMode::Beside, false, kWiiU, both, 1600, 900);
    Check(p.width == 1792 && p.height == 720 && Is(p.rects[0], 0, 0, 1280, 720) && Is(p.rects[1], 1280, 432, 512, 288), "beside: the GamePad's at the lower right, 2/5 as wide");
    Screens_Draw(p, both, out);
    width = p.width;
    Check(out.size() == (size_t)1792 * 720 * 4 && is(0, 0, 1) && is(1279, 719, 1) && is(1280, 0, 0) && is(1791, 431, 0) && is(1280, 432, 30) && is(1791, 719, 30), "beside: drawn");
    auto hit = Screens_Hit(kWiiU, p.rects, p.options, 1280 + 256, 432 + 144);
    Check(hit.screen == 1 && Near(hit.x, 427) && Near(hit.y, 240) && Screens_Hit(kWiiU, p.rects, p.options, 100, 100).screen == -1, "beside: touched where it lies");

    p = Screens_Plan(ScreensMode::Corner, false, kWiiU, both, 1920, 1080);
    Check(p.width == 1280 && p.height == 720 && Is(p.rects[0], 0, 0, 1280, 720) && p.rects[1].x + p.rects[1].w == 1280 && p.rects[1].y + p.rects[1].h == 720, "corner: over the large one");
    Screens_Draw(p, both, out);
    width = p.width;
    Check(is(0, 0, 1) && is(1279, 719, 30), "corner: drawn on top");

    p = Screens_Plan(ScreensMode::MainOnly, false, kWiiU, both, 1920, 1080);
    Check(p.width == 1280 && p.rects[0].w == 1280 && p.rects[1].w == 0, "the television only");
    p = Screens_Plan(ScreensMode::MainOnly, true, kWiiU, both, 1920, 1080);
    Check(p.width == 854 && p.height == 480 && p.rects[1].w == 854 && p.rects[0].w == 0 && p.options.main == 1, "swapped: the GamePad only");
    p = Screens_Plan(ScreensMode::SecondOnly, true, kWiiU, both, 1920, 1080);
    Check(p.options.main == 0 && p.rects[0].w == 1280, "the GamePad only, swapped: the television");
    p = Screens_Plan(ScreensMode::Windows, false, kWiiU, both, 1920, 1080);
    Check(p.width == 1280 && p.rects[1].w == 0, "a window each: the television in the game's");

    // a game that draws only one of them
    const std::vector<ScreenPicture> tv = { both[0], {} }, pad = { {}, both[1] };
    for (const ScreensMode m : { ScreensMode::Beside, ScreensMode::Corner, ScreensMode::Stacked, ScreensMode::SideBySide, ScreensMode::MainOnly, ScreensMode::SecondOnly })
        for (const bool swapped : { false, true })
        {
            p = Screens_Plan(m, swapped, kWiiU, tv, 1920, 1080);
            Check(p.width == 1280 && p.height == 720 && p.rects[0].w == 1280 && p.rects[1].w == 0, "only the television has a picture");
            p = Screens_Plan(m, swapped, kWiiU, pad, 1920, 1080);
            Check(p.width == 854 && p.height == 480 && p.rects[1].w == 854 && p.rects[0].w == 0, "only the GamePad has a picture");
            Check(Screens_Plan(m, swapped, kWiiU, { {}, {} }, 1920, 1080).width == 0, "none has a picture");
        }

    // every way, window and size of picture: what is drawn lies inside the picture, and touches go where the screen is
    for (const ScreensMode m : { ScreensMode::Beside, ScreensMode::Corner, ScreensMode::Stacked, ScreensMode::SideBySide })
        for (const auto& [w, h] : { std::pair(0, 0), std::pair(1, 1), std::pair(640, 480), std::pair(1920, 1080), std::pair(400, 1600), std::pair(5000, 90), std::pair(3, 9000) })
            for (const auto& [pw, ph] : { std::pair(1280u, 720u), std::pair(640u, 360u), std::pair(1u, 1u), std::pair(3u, 2u) })
                for (const bool swapped : { false, true })
                {
                    const std::vector<ScreenPicture> some = { Filled(pw, ph, 1, 1, 1), Filled(pw, ph, 30, 30, 30) };
                    p = Screens_Plan(m, swapped, kWiiU, some, w, h);
                    bool inside = p.width > 0 && p.height > 0 && p.width <= 5376 && p.height <= 3840;
                    for (const ScreenRect& r : p.rects)
                        inside &= r.w >= 1 && r.h >= 1 && r.x >= 0 && r.y >= 0 && r.x + r.w <= (float)p.width && r.y + r.h <= (float)p.height && r.x == std::floor(r.x) && r.w == std::floor(r.w);
                    Check(inside, "together: inside the picture (way " + std::to_string((int)m) + ", window " + std::to_string(w) + " x " + std::to_string(h) + ", picture " + std::to_string(pw) + ")");
                    if (!inside || pw < 640) continue;       // (so few pixels: both can lie on the same ones)
                    Screens_Draw(p, some, out);
                    width = p.width;
                    const ScreenRect& r = p.rects[1];
                    const uint32_t x = (uint32_t)(r.x + r.w / 2), y = (uint32_t)(r.y + r.h / 2);
                    if (!swapped || m != ScreensMode::Corner) Check(is(x, y, 30), "together: drawn at its place (way " + std::to_string((int)m) + (swapped ? ", swapped" : "") + ", window " + std::to_string(w) + " x " + std::to_string(h) + ", picture " + std::to_string(pw) + ")");
                }
}
}  // namespace

int Screens_Test()
{
    ByNumbers();
    Automatic();
    Turned();
    Touch();
    AutomaticTurned();
    Several();
    Whole();
    Always();
    Modes();
    Together();
    return s_failures;
}
