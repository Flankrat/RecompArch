// SPDX-License-Identifier: GPL-3.0-or-later
// Layouts of a console's screens and the way back from a point to a screen (screens.h).
#include "family/screens.h"

#include <algorithm>
#include <cmath>

namespace
{
struct Size { float w, h; };

// A screen as it stands in the area: turned a quarter, width and height change places
Size Turned(const ScreenDesc& s, int turn) { return turn & 1 ? Size{ s.height, s.width } : Size{ s.width, s.height }; }

float Fit(Size s, float w, float h, bool whole)
{
    const float scale = std::min(w / s.w, h / s.h);
    return whole && scale >= 1 ? std::floor(scale) : scale;
}

// (whole-number scaling is for sharp pixels: then the corner lies on a whole pixel too)
void Place(ScreenRect& r, Size s, float scale, float x, float y, float w, float h, bool whole, int turn)
{
    r = { x + (w - s.w * scale) / 2, y + (h - s.h * scale) / 2, s.w * scale, s.h * scale, turn };
    if (whole && scale >= 1) r.x = std::floor(r.x), r.y = std::floor(r.y);
}

// How large the screens get in a row or a column
Size Together(const std::vector<Size>& size, const std::vector<int>& order, bool column, float gap)
{
    Size all{ 0, 0 };
    for (int i : order)
    {
        float& along = column ? all.h : all.w;
        float& across = column ? all.w : all.h;
        along += (column ? size[i].h : size[i].w) + (i == order.front() ? 0 : gap);
        across = std::max(across, column ? size[i].w : size[i].h);
    }
    return all;
}

bool Shown(const ScreenDesc& s) { return s.visible && s.width > 0 && s.height > 0; }

// The large or only screen: the chosen one, or the first that is shown; -1: none is
int MainScreen(const std::vector<ScreenDesc>& screens, int chosen)
{
    if (chosen >= 0 && (size_t)chosen < screens.size() && Shown(screens[chosen])) return chosen;
    for (size_t i = 0; i < screens.size(); i++)
        if (Shown(screens[i])) return (int)i;
    return -1;
}

// A share of a length as a place on it, never the length itself: that is the next pixel's
float On(float share, float length) { return std::min(share * length, std::nextafter(length, 0.0f)); }

// The screens in a row or a column at one scale, in the middle of the area
void Line(const std::vector<Size>& size, const std::vector<int>& order, bool column, float gap, float w, float h,
          bool whole, int turn, std::vector<ScreenRect>& out)
{
    const Size all = Together(size, order, column, gap);
    const float scale = Fit(all, w, h, whole);
    float at = column ? (h - all.h * scale) / 2 : (w - all.w * scale) / 2;
    for (int i : order)
    {
        const float len = (column ? size[i].h : size[i].w) * scale;
        if (column) Place(out[i], size[i], scale, 0, at, w, len, whole, turn);
        else Place(out[i], size[i], scale, at, 0, len, h, whole, turn);
        at += len + gap * scale;
    }
}
}  // namespace

std::vector<ScreenRect> Screens_Layout(const std::vector<ScreenDesc>& screens, float areaW, float areaH,
                                       const ScreenOptions& o)
{
    std::vector<ScreenRect> out(screens.size());
    if (!(areaW > 0) || !(areaH > 0)) return out;
    const int turn = o.turn & 3;
    std::vector<Size> size;
    std::vector<int> shown;
    for (size_t i = 0; i < screens.size(); i++)
    {
        size.push_back(Turned(screens[i], turn));
        if (Shown(screens[i])) shown.push_back((int)i);
    }
    if (shown.empty()) return out;
    const int main = MainScreen(screens, o.main);
    std::vector<int> small;
    for (int i : shown)
        if (i != main) small.push_back(i);

    ScreenLayout layout = o.layout;
    if (layout == ScreenLayout::Automatic)
    {
        // (screens of quite different size: a TV and the pad in your hands)
        const float a = size[main].w * size[main].h;
        const bool uneven = std::any_of(small.begin(), small.end(), [&](int i) {
            const float b = size[i].w * size[i].h;
            return std::max(a, b) > 2 * std::min(a, b);
        });
        // The larger picture of the two, for the console as it is held: a quarter turn makes a row of a stack.
        // (Even: as the console itself has them, one above the other)
        const bool lying = turn & 1;
        const float stacked = Fit(Together(size, shown, !lying, std::max(0.0f, o.gap)), areaW, areaH, o.whole);
        const float beside = Fit(Together(size, shown, lying, 0), areaW, areaH, o.whole);
        layout = uneven && areaH <= areaW ? ScreenLayout::OneLarge : stacked >= beside ? ScreenLayout::Stacked : ScreenLayout::SideBySide;
    }
    if (small.empty()) layout = ScreenLayout::OneOnly;

    // Turned consoles: what lay below now lies left (one quarter), above (two) or right (three)
    std::vector<int> order = shown;
    const bool column = (layout == ScreenLayout::Stacked) != ((turn & 1) != 0);
    if (layout == ScreenLayout::Stacked ? turn == 1 || turn == 2 : turn == 2 || turn == 3) std::reverse(order.begin(), order.end());

    switch (layout)
    {
    case ScreenLayout::Stacked:
    case ScreenLayout::SideBySide:
        Line(size, order, column, layout == ScreenLayout::Stacked ? std::max(0.0f, o.gap) : 0, areaW, areaH, o.whole, turn, out);
        break;
    case ScreenLayout::OneLarge:
    {
        // A quarter of the area for the small ones, on the side where the area has more to spare
        const bool right = areaW / areaH >= size[main].w / size[main].h;
        const float strip = (right ? areaW : areaH) / 4;
        const float w = right ? areaW - strip : areaW, h = right ? areaH : areaH - strip;
        Place(out[main], size[main], Fit(size[main], w, h, o.whole), 0, 0, w, h, o.whole, turn);
        const float each = (right ? areaH : areaW) / (float)small.size();
        const bool low = o.corner == ScreenCorner::BottomLeft || o.corner == ScreenCorner::BottomRight;
        const bool far = o.corner == ScreenCorner::TopRight || o.corner == ScreenCorner::BottomRight;
        for (size_t k = 0; k < small.size(); k++)
        {
            const Size s = size[small[k]];
            const float sw = right ? strip : each, sh = right ? each : strip;
            ScreenRect& r = out[small[k]];
            Place(r, s, Fit(s, sw, sh, o.whole), right ? w : k * each, right ? k * each : h, sw, sh, o.whole, turn);
            if (right) r.y = low ? k * each + sh - r.h : k * each;
            else r.x = far ? k * each + sw - r.w : k * each;
            if (o.whole && r.w >= s.w) r.x = std::floor(r.x), r.y = std::floor(r.y);
        }
        break;
    }
    case ScreenLayout::PictureInPicture:
    {
        Place(out[main], size[main], Fit(size[main], areaW, areaH, o.whole), 0, 0, areaW, areaH, o.whole, turn);
        const bool low = o.corner == ScreenCorner::BottomLeft || o.corner == ScreenCorner::BottomRight;
        const bool far = o.corner == ScreenCorner::TopRight || o.corner == ScreenCorner::BottomRight;
        const float boxW = areaW / 3, boxH = areaH / 3;
        float along = 0;
        for (int i : small)
        {
            const float scale = Fit(size[i], boxW, boxH, o.whole);
            const float w = size[i].w * scale, h = size[i].h * scale;
            out[i] = { far ? areaW - w : 0, low ? areaH - h - along : along, w, h, turn };
            if (o.whole && scale >= 1) out[i].x = std::floor(out[i].x), out[i].y = std::floor(out[i].y);
            along += h;
        }
        break;
    }
    default:
        Place(out[main], size[main], Fit(size[main], areaW, areaH, o.whole), 0, 0, areaW, areaH, o.whole, turn);
    }
    return out;
}

ScreenHit Screens_Hold(const std::vector<ScreenDesc>& screens, const std::vector<ScreenRect>& rects, int screen,
                       float px, float py)
{
    if (screen < 0 || (size_t)screen >= rects.size() || (size_t)screen >= screens.size() || !(rects[screen].w > 0) || std::isnan(px) || std::isnan(py)) return {};
    const ScreenRect& r = rects[screen];
    const float u = std::clamp((px - r.x) / r.w, 0.0f, 1.0f), v = std::clamp((py - r.y) / r.h, 0.0f, 1.0f);
    float x = u, y = v;   // back from the turned picture to the screen's own directions
    switch (r.turn & 3)
    {
    case 1: x = v, y = 1 - u; break;
    case 2: x = 1 - u, y = 1 - v; break;
    case 3: x = 1 - v, y = u; break;
    }
    return { screen, On(x, screens[screen].width), On(y, screens[screen].height) };
}

ScreenHit Screens_Hit(const std::vector<ScreenDesc>& screens, const std::vector<ScreenRect>& rects,
                      const ScreenOptions& options, float px, float py)
{
    auto on = [&](size_t i) {
        const ScreenRect& r = rects[i];
        return r.w > 0 && px >= r.x && px < r.x + r.w && py >= r.y && py < r.y + r.h;
    };
    // The small ones are drawn over the main one: they are asked first
    const int main = MainScreen(screens, options.main);
    int found = -1;
    for (size_t i = 0; i < screens.size() && i < rects.size(); i++)
        if (on(i) && (found < 0 || found == main)) found = (int)i;
    // (a screen without touch still covers what is under it)
    return found >= 0 && screens[found].touch ? Screens_Hold(screens, rects, found, px, py) : ScreenHit{};
}
