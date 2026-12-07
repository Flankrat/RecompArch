// SPDX-License-Identifier: GPL-2.0-only
// Launcher window and installer dialogs on Linux: SDL3 windows, ImGui's
// SDL3 backend, SDL's file dialog (desktop portal or zenity) and a small progress window.
#include "../ui.h"
#include "app_info.h"
#include "../platform.h"
#include "../window.h"
#include "sdl.h"
#include "file_picker.h"
#include "../../log.h"
#include "../../install/releases.h"

#include <imgui.h>
#include <imgui_impl_sdl3.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <vector>

// ---------------------------------------------------------------- ImGui platform backend
void UiBackend_Init(void* window)
{
    ImGui_ImplSDL3_InitForD3D((SDL_Window*)window);
    // in game the event loop shows and hides the cursor (platform/linux/window.cpp)
    if (window == Window_Handle()) ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
}

void UiBackend_NewFrame() { ImGui_ImplSDL3_NewFrame(); }
void UiBackend_Shutdown() { ImGui_ImplSDL3_Shutdown(); }

// ---------------------------------------------------------------- launcher window
static SDL_Window* s_launcher = nullptr;

void* UiWindow_Create(const char* title, int w, int h)
{
    SDL_Rect usable;
    if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable))
    {
        w = std::min(w, usable.w * 9 / 10);
        h = std::min(h, usable.h * 9 / 10);
    }
    s_launcher = SDL_CreateWindow(title, w, h, SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_VULKAN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!s_launcher) LOG_WARN("launcher: SDL_CreateWindow failed ({})", SDL_GetError());
    else Sdl_SetAppIcon(s_launcher);
    return s_launcher;
}

void UiWindow_Show() { SDL_ShowWindow(s_launcher); }

// (SDL gathers the system's events into its queue, where UiWindow_Pump finds them later: the
// desktop sees a window that answers)
void UiWindow_KeepResponding() { SDL_PumpEvents(); }

bool UiWindow_Pump(uint32_t& resizeW, uint32_t& resizeH)
{
    resizeW = resizeH = 0;
    bool open = true;
    SDL_Event e;
    while (SDL_PollEvent(&e))
    {
        // another window's events aren't the hub's: SDL sends every window's to this one queue,
        // and the OpenGL check (Graphics > Backend, Window_GLProbe) makes a hidden 16x16 window,
        // whose size the hub took for its own (its picture drawn 16x16 and stretched)
        if (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST && s_launcher &&
            e.window.windowID != SDL_GetWindowID(s_launcher))
            continue;
        Input_HandleEvent(e);
        if (ImGui::GetCurrentContext()) ImGui_ImplSDL3_ProcessEvent(&e);
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) open = false;
        if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
        {
            resizeW = (uint32_t)std::max(1, e.window.data1);
            resizeH = (uint32_t)std::max(1, e.window.data2);
        }
    }
    return open;
}

void UiWindow_SetFullscreen(bool on)
{
    if (s_launcher) SDL_SetWindowFullscreen(s_launcher, on);
}

bool UiWindow_Fullscreen() { return s_launcher && (SDL_GetWindowFlags(s_launcher) & SDL_WINDOW_FULLSCREEN); }

void UiWindow_SetOnTop(bool on)
{
    if (s_launcher) SDL_SetWindowAlwaysOnTop(s_launcher, on);
}

void UiWindow_Destroy()
{
    if (s_launcher) SDL_DestroyWindow(s_launcher);
    s_launcher = nullptr;
}

// ---------------------------------------------------------------- the desktop
// SDL_OpenURL runs xdg-open (or the desktop portal)
void Shell_OpenUrl(const std::string& url)
{
    if (!SDL_OpenURL(url.c_str())) LOG_WARN("cannot open {} ({})", url, SDL_GetError());
}

void Shell_OpenFolder(const std::filesystem::path& dir)
{
    std::string url = "file://";
    for (unsigned char c : std::filesystem::absolute(dir).string())
        if (isalnum(c) || strchr("/-._~", c)) url += (char)c;
        else url += std::format("%{:02X}", c);
    Shell_OpenUrl(url);
}

// ---------------------------------------------------------------- installer dialogs
namespace
{
struct PickState
{
    std::atomic<bool> done{ false };
    bool ok = false;
    std::string path, error;
};

void SDLCALL OnPicked(void* userdata, const char* const* files, int)
{
    PickState* st = (PickState*)userdata;
    if (!files) st->error = SDL_GetError();
    else if (files[0])
    {
        st->path = files[0];
        st->ok = true;
    }
    st->done = true;
}

// The desktop's file-open dialog with these file types and title. fallback: what the player
// can do instead when there is no dialog at all.
// (folder: pick a folder instead of a file; no filters then)
bool PickFile(std::filesystem::path& out, const SDL_DialogFileFilter* filters, int filterCount, const char* title,
              const std::string& fallback, bool folder = false)
{
    PickState st;
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, (void*)filters);
    SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, filterCount);
    SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, s_launcher);
    SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title);
    if (const char* home = getenv("HOME")) SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, home);
    SDL_ShowFileDialogWithProperties(folder ? SDL_FILEDIALOG_OPENFOLDER : SDL_FILEDIALOG_OPENFILE, OnPicked, &st, props);
    // the dialog answers from the event loop (desktop portal) or a helper thread (zenity)
    while (!st.done)
    {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 50)) Input_HandleEvent(e);
    }
    SDL_DestroyProperties(props);
    if (!st.error.empty())
    {
        // no desktop file dialog (no xdg-desktop-portal, no zenity): the program's own picker,
        // listing the first filter's extensions
        LOG_INFO("file dialog: {}; using the built-in picker", st.error);
        std::vector<std::string> exts;
        if (filterCount > 0)
            for (std::string p = filters[0].pattern; !p.empty();)
            {
                size_t semi = p.find(';');
                exts.push_back(p.substr(0, semi));
                p = semi == std::string::npos ? "" : p.substr(semi + 1);
            }
        bool noWindow = false;
        if (FilePicker_Run(out, title, exts, folder, noWindow)) return true;
        if (noWindow)   // not even a window of its own: what the player can do instead
            Platform_MessageBox(AppInfo::kTitle, "No file dialog could be shown.\n\n" + fallback, MsgButtons::Ok,
                                MsgIcon::Error);
        return false;
    }
    if (st.ok) out = st.path;
    return st.ok;
}
}   // namespace

bool Dialog_PickDiscImage(std::filesystem::path& out)
{
    // (Xbox game folders only in a build with those cores)
    static const SDL_DialogFileFilter filters[] = {
        { AppInfo::kHasXbox360 || AppInfo::kHasXbox ? "Disc images and Xbox game folders" : "GameCube and Wii disc images",
          "iso;rvz;wia;wbfs;ciso;gcz;nfs;xiso;xex;xbe" },
        { "All files", "*" },
    };
    return PickFile(out, filters, 2, "Select your disc image",
                    "Put your disc image in " + (Platform_UserDir() / "game").string() +
                        ", or set iso = <path of the image> in " + (Platform_UserDir() / "config.ini").string() +
                        ", and start the game again.");
}

bool Dialog_PickZip(std::filesystem::path& out, const std::string& title)
{
    static const SDL_DialogFileFilter filters[] = { { "Zip files", "zip" }, { "All files", "*" } };
    return PickFile(out, filters, 2, title.c_str(),
                    "The README's Project+ section has the command that does the same.");
}

bool Dialog_PickKeyFile(std::filesystem::path& out, const std::string& title)
{
    static const SDL_DialogFileFilter filters[] = { { "Key files", "key;bin;txt" }, { "All files", "*" } };
    return PickFile(out, filters, 2, title.c_str(), "Type the key into the launcher instead.");
}

bool Dialog_PickFolder(std::filesystem::path& out, const std::string& title)
{
    return PickFile(out, nullptr, 0, title.c_str(), "Install your games one by one with \"Install a game...\" instead.", true);
}

bool Dialog_PickSaveFile(std::filesystem::path& out, const std::string& title)
{
    static const SDL_DialogFileFilter filters[] = { { "GameCube saves and memory cards", "gci;gcs;sav;raw;gcp;mci" },
                                                    { "All files", "*" } };
    return PickFile(out, filters, 2, title.c_str(), "Copy the .gci files into the game's nand/memcard folder instead.");
}

bool Dialog_PickGbaFile(std::filesystem::path& out, const std::string& title, bool bios)
{
    static const SDL_DialogFileFilter roms[] = { { "Game Boy Advance ROMs", "gba;gbc;gb;agb;cgb;sgb;mb" }, { "All files", "*" } };
    static const SDL_DialogFileFilter biosFiles[] = { { "GBA BIOS", "bin;rom" }, { "All files", "*" } };
    return PickFile(out, bios ? biosFiles : roms, 2, title.c_str(), "Type its path into config.ini's [GBA] section instead.");
}

bool Dialog_PickFigureFile(std::filesystem::path& out, const std::string& title, bool infinity)
{
    static const SDL_DialogFileFilter sky[] = { { "Skylander files", "sky;bin;dmp;dump" }, { "All files", "*" } };
    static const SDL_DialogFileFilter inf[] = { { "Infinity figure files", "bin" }, { "All files", "*" } };
    return PickFile(out, infinity ? inf : sky, 2, title.c_str(), "Copy the figure file into the skylanders / infinity folder instead.");
}

// A small window with two lines of text, a progress bar and a Cancel button.
namespace
{
struct Progress
{
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    std::string line1, line2;
    bool cancel = false;
    SDL_FRect button{};
};
constexpr int kW = 560, kH = 170;
}   // namespace

ProgressDialog::ProgressDialog(const std::string& title, const std::string& line1, const std::string& line2) : impl(new Progress())
{
    Progress* p = (Progress*)impl;
    p->line1 = line1;
    p->line2 = line2.size() > 64 ? "..." + line2.substr(line2.size() - 61) : line2;
    if (!SDL_CreateWindowAndRenderer(title.c_str(), kW, kH, 0, &p->window, &p->renderer))
        LOG_WARN("progress window: {}", SDL_GetError());
    p->button = { kW - 110.0f, kH - 46.0f, 90.0f, 30.0f };
}

ProgressDialog::~ProgressDialog()
{
    Progress* p = (Progress*)impl;
    if (p->renderer) SDL_DestroyRenderer(p->renderer);
    if (p->window) SDL_DestroyWindow(p->window);
    delete p;
}

bool ProgressDialog::Update(uint64_t done, uint64_t total)
{
    Progress* p = (Progress*)impl;
    SDL_Event e;
    while (SDL_PollEvent(&e))
    {
        // another window's events aren't the hub's: SDL sends every window's to this one queue,
        // and the OpenGL check (Graphics > Backend, Window_GLProbe) makes a hidden 16x16 window,
        // whose size the hub took for its own (its picture drawn 16x16 and stretched)
        if (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST && s_launcher &&
            e.window.windowID != SDL_GetWindowID(s_launcher))
            continue;
        Input_HandleEvent(e);
        if (!p->window || SDL_GetWindowFromEvent(&e) != p->window) continue;
        if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) p->cancel = true;
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE) p->cancel = true;
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
        {
            SDL_FPoint pt{ e.button.x, e.button.y };
            if (SDL_PointInRectFloat(&pt, &p->button)) p->cancel = true;
        }
    }
    if (p->renderer)
    {
        SDL_Renderer* r = p->renderer;
        SDL_SetRenderDrawColor(r, 16, 16, 14, 255);
        SDL_RenderClear(r);
        SDL_SetRenderScale(r, 1.5f, 1.5f);
        SDL_SetRenderDrawColor(r, 230, 230, 225, 255);
        SDL_RenderDebugText(r, 14, 14, p->line1.c_str());
        SDL_SetRenderDrawColor(r, 150, 150, 145, 255);
        SDL_RenderDebugText(r, 14, 30, p->line2.c_str());
        SDL_SetRenderScale(r, 1.0f, 1.0f);
        SDL_FRect bar{ 20, 76, kW - 40.0f, 22 };
        SDL_SetRenderDrawColor(r, 60, 60, 58, 255);
        SDL_RenderFillRect(r, &bar);
        bar.w *= total ? (float)((double)done / total) : 0.0f;
        SDL_SetRenderDrawColor(r, 40, 110, 230, 255);
        SDL_RenderFillRect(r, &bar);
        SDL_SetRenderDrawColor(r, 80, 80, 78, 255);
        SDL_RenderFillRect(r, &p->button);
        SDL_SetRenderDrawColor(r, 230, 230, 225, 255);
        SDL_RenderDebugText(r, p->button.x + 21, p->button.y + 11, p->cancel ? "...." : "Cancel");
        SDL_RenderPresent(r);
    }
    return p->cancel;
}
