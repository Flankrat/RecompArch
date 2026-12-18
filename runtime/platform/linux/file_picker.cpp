// SPDX-License-Identifier: GPL-2.0-or-later
// The program's own file and folder picker on Linux, for when the desktop has no file dialog
// SDL can use (neither the xdg-desktop-portal service nor zenity: a minimal desktop, a
// window manager on its own, WSL). A small SDL window like the progress window
// (linux/ui.cpp), drawn with SDL's built-in debug font, so it needs nothing the program
// doesn't already have.
//   Mouse: click to select, double-click to open a folder or choose a file, the wheel scrolls.
//   Keys: Up/Down/PageUp/PageDown/Home/End move, Enter opens or chooses, Backspace goes up a
//   folder, Esc cancels; typing jumps to the next entry starting with that letter.
#include "file_picker.h"
#include "sdl.h"
#include "../../log.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
constexpr int kW = 900, kH = 600;
constexpr float kScale = 2.0f;                 // the 8x8 debug font at 16 px
constexpr float kLine = 22.0f;                 // a list row, in window pixels
constexpr float kListTop = 70.0f, kListBottom = kH - 64.0f;
constexpr int kRows = (int)((kListBottom - kListTop) / kLine);

struct Entry
{
    std::string name;
    bool dir;
};

std::string Lower(std::string s)
{
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// The folder's entries: ".." first, then folders, then the files with one of the extensions
// (all files if exts is empty or has "*"); hidden ones (".name") are left out
std::vector<Entry> List(const fs::path& dir, const std::vector<std::string>& exts, bool foldersOnly)
{
    std::vector<Entry> dirs, files;
    std::error_code ec;
    for (auto it = fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::directory_iterator(); it.increment(ec))
    {
        std::string name = it->path().filename().string();
        if (name.empty() || name[0] == '.') continue;
        std::error_code e2;
        if (it->is_directory(e2)) dirs.push_back({ name, true });
        else if (!foldersOnly)
        {
            std::string ext = Lower(it->path().extension().string());
            if (!ext.empty()) ext.erase(0, 1);
            bool any = exts.empty() || std::find(exts.begin(), exts.end(), "*") != exts.end();
            if (any || std::find(exts.begin(), exts.end(), ext) != exts.end()) files.push_back({ name, false });
        }
    }
    auto byName = [](const Entry& a, const Entry& b) { return Lower(a.name) < Lower(b.name); };
    std::sort(dirs.begin(), dirs.end(), byName);
    std::sort(files.begin(), files.end(), byName);
    std::vector<Entry> out;
    if (dir.has_parent_path() && dir != dir.root_path()) out.push_back({ "..", true });
    out.insert(out.end(), dirs.begin(), dirs.end());
    out.insert(out.end(), files.begin(), files.end());
    return out;
}

// the end of a long text, so the part that matters (the file name) stays visible
std::string Tail(const std::string& s, size_t chars)
{
    return s.size() <= chars ? s : "..." + s.substr(s.size() - (chars - 3));
}

void Text(SDL_Renderer* r, float x, float y, const std::string& s, Uint8 c)
{
    SDL_SetRenderDrawColor(r, c, c, (Uint8)(c - 5), 255);
    SDL_SetRenderScale(r, kScale, kScale);
    SDL_RenderDebugText(r, x / kScale, y / kScale, s.c_str());
    SDL_SetRenderScale(r, 1.0f, 1.0f);
}

void Button(SDL_Renderer* r, const SDL_FRect& b, const char* label, bool enabled)
{
    SDL_SetRenderDrawColor(r, enabled ? 40 : 50, enabled ? 90 : 50, enabled ? 200 : 55, 255);
    SDL_RenderFillRect(r, &b);
    Text(r, b.x + (b.w - (float)strlen(label) * 8 * kScale) / 2, b.y + (b.h - 8 * kScale) / 2, label,
         enabled ? 235 : 130);
}
}   // namespace

bool FilePicker_Run(fs::path& out, const std::string& title, const std::vector<std::string>& extsIn, bool folder,
                    bool& noWindow)
{
    noWindow = false;
    SDL_Window* window = nullptr;
    SDL_Renderer* r = nullptr;
    if (!SDL_CreateWindowAndRenderer(title.c_str(), kW, kH, 0, &window, &r))
    {
        LOG_WARN("file picker: {}", SDL_GetError());
        noWindow = true;
        return false;
    }
    std::vector<std::string> exts;
    for (const std::string& e : extsIn) exts.push_back(Lower(e));

    const char* home = getenv("HOME");
    fs::path dir = home && *home ? fs::path(home) : fs::current_path();
    std::vector<Entry> entries = List(dir, exts, folder);
    int sel = 0, top = 0;
    Uint64 lastClick = 0;
    int lastClickRow = -1;
    bool done = false, chosen = false;
    SDL_FRect okButton{ kW - 400.0f, kH - 50.0f, 260.0f, 36.0f };   // (fits "Use this folder")
    SDL_FRect cancelButton{ kW - 130.0f, kH - 50.0f, 110.0f, 36.0f };
    auto enter = [&](const fs::path& d) {
        std::error_code ec;
        dir = fs::weakly_canonical(d, ec);
        entries = List(dir, exts, folder);
        sel = top = 0;
    };
    // Enter / double-click / the button on the selected entry: open a folder, choose a file
    auto activate = [&] {
        if (sel < 0 || sel >= (int)entries.size()) return;
        const Entry& e = entries[sel];
        if (e.dir) enter(e.name == ".." ? dir.parent_path() : dir / e.name);
        else
        {
            out = dir / e.name;
            chosen = done = true;
        }
    };
    while (!done)
    {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 100))
            do
            {
                if (SDL_GetWindowFromEvent(&e) != window)
                {
                    if (e.type == SDL_EVENT_QUIT) done = true;
                    continue;
                }
                switch (e.type)
                {
                case SDL_EVENT_WINDOW_CLOSE_REQUESTED: done = true; break;
                case SDL_EVENT_MOUSE_WHEEL:
                    top = std::clamp(top - (int)(e.wheel.y * 3), 0, std::max(0, (int)entries.size() - kRows));
                    break;
                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                {
                    SDL_FPoint pt{ e.button.x, e.button.y };
                    if (SDL_PointInRectFloat(&pt, &cancelButton)) done = true;
                    else if (SDL_PointInRectFloat(&pt, &okButton))
                    {
                        if (folder)
                        {
                            out = dir;
                            chosen = done = true;
                        }
                        else activate();
                    }
                    else if (pt.y >= kListTop && pt.y < kListTop + kRows * kLine)
                    {
                        int row = top + (int)((pt.y - kListTop) / kLine);
                        if (row < (int)entries.size())
                        {
                            Uint64 now = SDL_GetTicks();
                            bool twice = row == lastClickRow && now - lastClick < 400;
                            sel = row;
                            lastClick = now;
                            lastClickRow = row;
                            if (twice)
                            {
                                lastClickRow = -1;
                                activate();
                            }
                        }
                    }
                    break;
                }
                case SDL_EVENT_KEY_DOWN:
                    switch (e.key.key)
                    {
                    case SDLK_ESCAPE: done = true; break;
                    case SDLK_RETURN:
                    case SDLK_KP_ENTER: activate(); break;
                    case SDLK_BACKSPACE: enter(dir.parent_path()); break;
                    case SDLK_UP: sel = std::max(0, sel - 1); break;
                    case SDLK_DOWN: sel = std::min((int)entries.size() - 1, sel + 1); break;
                    case SDLK_PAGEUP: sel = std::max(0, sel - kRows); break;
                    case SDLK_PAGEDOWN: sel = std::min((int)entries.size() - 1, sel + kRows); break;
                    case SDLK_HOME: sel = 0; break;
                    case SDLK_END: sel = (int)entries.size() - 1; break;
                    default:
                        // a letter or digit: the next entry that starts with it
                        if (e.key.key < 128 && isalnum((int)e.key.key))
                        {
                            char c = (char)tolower((int)e.key.key);
                            for (int i = 1; i <= (int)entries.size(); i++)
                            {
                                int k = (sel + i) % (int)entries.size();
                                if (!entries[k].name.empty() && tolower((unsigned char)entries[k].name[0]) == c)
                                {
                                    sel = k;
                                    break;
                                }
                            }
                        }
                    }
                    // keep the selection in view
                    if (sel < top) top = sel;
                    if (sel >= top + kRows) top = sel - kRows + 1;
                    break;
                default: break;
                }
            } while (!done && SDL_PollEvent(&e));

        // draw: the folder, its entries, the buttons
        SDL_SetRenderDrawColor(r, 13, 17, 23, 255);
        SDL_RenderClear(r);
        Text(r, 16, 12, folder ? "Choose a folder (double-click opens one)" : "Choose a file (double-click opens or chooses)", 150);
        Text(r, 16, 38, Tail(dir.string(), (kW - 32) / 16), 235);
        for (int row = 0; row < kRows && top + row < (int)entries.size(); row++)
        {
            int i = top + row;
            float y = kListTop + row * kLine;
            if (i == sel)
            {
                SDL_FRect hl{ 8, y, kW - 16.0f, kLine };
                SDL_SetRenderDrawColor(r, 30, 70, 160, 255);
                SDL_RenderFillRect(r, &hl);
            }
            const Entry& en = entries[i];
            std::string label = en.dir ? (en.name == ".." ? "[up one folder]" : en.name + "/") : en.name;
            Text(r, 16, y + 3, Tail(label, (kW - 32) / 16), en.dir ? 200 : 235);
        }
        if (entries.empty()) Text(r, 16, kListTop + 3, "(nothing here)", 130);
        bool fileSelected = sel >= 0 && sel < (int)entries.size() && !entries[sel].dir;
        Button(r, okButton, folder ? "Use this folder" : (fileSelected ? "Choose" : "Open"),
               folder || (sel >= 0 && sel < (int)entries.size()));
        Button(r, cancelButton, "Cancel", true);
        SDL_RenderPresent(r);
    }
    SDL_DestroyRenderer(r);
    SDL_DestroyWindow(window);
    return chosen;
}
