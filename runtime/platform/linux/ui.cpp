// SPDX-License-Identifier: GPL-3.0-or-later
// The launcher's window, file dialogs and the progress window on desktop Linux and macOS, all through
// SDL3 (ImGui draws the launcher through its SDL3 backend). File dialogs go through SDL's
// portal or zenity support; without either the program's own picker (file_picker.h) is used.
#include "sdl.h"
#include "../ui.h"
#include "../window.h"
#include "../platform.h"
#include "../text_end.h"
#include "../../log.h"
#include "app_info.h"
#include "file_picker.h"
#include "../../install/install.h"

#include "imgui.h"
#include "imgui_impl_sdl3.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

void UiBackend_Init(void* nativeWindow)
{
#ifdef __APPLE__
    // (the hub's window has a renderer, ui_gfx_sdl.cpp; the game's is Vulkan's)
    SDL_Renderer* renderer = SDL_GetRenderer((SDL_Window*)nativeWindow);
    if (renderer) ImGui_ImplSDL3_InitForSDLRenderer((SDL_Window*)nativeWindow, renderer);
    else ImGui_ImplSDL3_InitForVulkan((SDL_Window*)nativeWindow);
#else
    ImGui_ImplSDL3_InitForD3D((SDL_Window*)nativeWindow);
#endif
    // In the game window the game's event loop decides whether the cursor shows.
    if (nativeWindow && nativeWindow == Window_Handle()) ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
}

void UiBackend_NewFrame() { ImGui_ImplSDL3_NewFrame(); }
void UiBackend_Shutdown() { ImGui_ImplSDL3_Shutdown(); }

static SDL_Window* s_startupWindow = nullptr;   // the launcher's window (null when there is none)
static bool s_closeAsked = false;               // the player closed it while a progress window took the events

void* UiWindow_Create(const char* caption, int pixelsWide, int pixelsHigh)
{
    // At most 90 % of the primary display's usable area.
    SDL_Rect usable{};
    if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable) && usable.w > 0 && usable.h > 0)
    {
        pixelsWide = std::min(pixelsWide, usable.w * 9 / 10);
        pixelsHigh = std::min(pixelsHigh, usable.h * 9 / 10);
    }
    s_closeAsked = false;
    // Hidden until the first frame is drawn (UiWindow_Show).
#ifdef __APPLE__
    constexpr SDL_WindowFlags kDrawnWith = 0;   // (SDL's renderer adds what it needs)
#else
    constexpr SDL_WindowFlags kDrawnWith = SDL_WINDOW_VULKAN;   // (dxvk)
#endif
    s_startupWindow = SDL_CreateWindow(caption, pixelsWide, pixelsHigh,
                                  SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | kDrawnWith | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!s_startupWindow)
        LOG_WARN("the launcher window could not be created: {}", SDL_GetError());
    else
        Sdl_SetAppIcon(s_startupWindow);
    return s_startupWindow;
}

void UiWindow_Show()
{
    if (s_startupWindow) SDL_ShowWindow(s_startupWindow);
}

// (SDL gathers the system's events into its queue, where UiWindow_Pump finds them later: the
// desktop sees a window that answers)
void UiWindow_KeepResponding() { SDL_PumpEvents(); }

static bool ClosesLauncher(const SDL_Event& e)
{
    return e.type == SDL_EVENT_QUIT || (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && s_startupWindow && e.window.windowID == SDL_GetWindowID(s_startupWindow));
}

// (still in the queue, or taken out of it by the progress window)
bool UiWindow_CloseAsked()
{
    if (s_closeAsked || SDL_HasEvent(SDL_EVENT_QUIT)) return true;
    SDL_Event waiting[16];
    const int count = SDL_PeepEvents(waiting, 16, SDL_PEEKEVENT, SDL_EVENT_WINDOW_CLOSE_REQUESTED, SDL_EVENT_WINDOW_CLOSE_REQUESTED);
    return std::any_of(waiting, waiting + std::max(count, 0), ClosesLauncher);
}

// What was dropped on the window: SDL tells file by file, between a begin and a complete
static std::vector<std::filesystem::path> s_dropping, s_dropped;
std::vector<std::filesystem::path> UiWindow_TakeDropped() { return std::exchange(s_dropped, {}); }

bool UiWindow_Pump(uint32_t& newWidth, uint32_t& newHeight)
{
    newWidth = newHeight = 0;
    bool open = !s_closeAsked;
    SDL_Event e;
    while (SDL_PollEvent(&e))
    {
        // Another window's window events (like the GL probe's tiny hidden one) must not
        // resize or close the launcher.
        if (s_startupWindow && e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST &&
            e.window.windowID != SDL_GetWindowID(s_startupWindow))
            continue;
        Input_HandleEvent(e);
        if (ImGui::GetCurrentContext()) ImGui_ImplSDL3_ProcessEvent(&e);
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
            open = false;
        else if (e.type == SDL_EVENT_DROP_BEGIN) s_dropping.clear();
        else if (e.type == SDL_EVENT_DROP_FILE && e.drop.data) s_dropping.emplace_back(e.drop.data);
        else if (e.type == SDL_EVENT_DROP_COMPLETE) s_dropped = std::exchange(s_dropping, {});
        else if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
        {
            newWidth = (uint32_t)std::max(1, (int)e.window.data1);
            newHeight = (uint32_t)std::max(1, (int)e.window.data2);
        }
    }
    return open;
}

void UiWindow_SetFullscreen(bool on)
{
    if (s_startupWindow) SDL_SetWindowFullscreen(s_startupWindow, on);
}

bool UiWindow_Fullscreen() { return s_startupWindow && (SDL_GetWindowFlags(s_startupWindow) & SDL_WINDOW_FULLSCREEN); }

void UiWindow_SetOnTop(bool on)
{
    if (s_startupWindow) SDL_SetWindowAlwaysOnTop(s_startupWindow, on);
}

void* UiWindow_Handle() { return s_startupWindow; }

void UiWindow_Destroy()
{
    if (!s_startupWindow) return;
    SDL_DestroyWindow(s_startupWindow);
    s_startupWindow = nullptr;
}

void Shell_OpenUrl(const std::string& url)
{
    if (!SDL_OpenURL(url.c_str())) LOG_WARN("could not open {}: {}", url, SDL_GetError());
}

void Shell_OpenFolder(const std::filesystem::path& folder)
{
    // A file:// address of the absolute path; every byte except A-Z a-z 0-9 / - . _ ~ is %XX.
    std::string path = std::filesystem::absolute(folder).string();
    std::string url = "file://";
    static const char kHex[] = "0123456789ABCDEF";
    for (unsigned char c : path)
    {
        bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '/' || c == '-' ||
                     c == '.' || c == '_' || c == '~';
        if (plain)
            url += (char)c;
        else
        {
            url += '%';
            url += kHex[c >> 4];
            url += kHex[c & 15];
        }
    }
    Shell_OpenUrl(url);
}

namespace
{
// What a file dialog answered; filled in by the callback (which may run on another thread).
struct DialogAnswer
{
    std::atomic<bool> done{false};
    bool ok = false;
    std::string path;
    std::string error;   // set when no dialog could be shown at all
};

// SDL's answer: null list = error, an empty list = cancelled, else the chosen path first.
void SDLCALL OnDialogAnswer(void* userdata, const char* const* files, int)
{
    DialogAnswer& a = *(DialogAnswer*)userdata;
    if (!files)
    {
        const char* err = SDL_GetError();
        a.error = err && *err ? err : "no file dialog";
    }
    else if (files[0])
    {
        a.path = files[0];
        a.ok = true;
    }
    a.done = true;
}

// Shows SDL's file (or folder) dialog and waits for it; without one, the built-in picker.
// fallback: what the player can do instead, if no dialog at all can be shown.
bool PickFile(std::filesystem::path& out, const SDL_DialogFileFilter* filters, int count, const char* title,
              const std::string& fallback, bool folder = false)
{
    DialogAnswer answer;
    SDL_PropertiesID props = SDL_CreateProperties();
    if (filters && count > 0)
    {
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, (void*)filters);
        SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, count);
    }
    SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, s_startupWindow);
    SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title);
    if (const char* home = getenv("HOME")) SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, home);
    SDL_ShowFileDialogWithProperties(folder ? SDL_FILEDIALOG_OPENFOLDER : SDL_FILEDIALOG_OPENFILE, OnDialogAnswer, &answer,
                                     props);
    // The portal answers through the event loop and zenity from a thread: keep events moving.
    while (!answer.done)
    {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 50)) Input_HandleEvent(e);
    }
    SDL_DestroyProperties(props);
    if (!answer.error.empty())
    {
        // Neither a desktop portal nor zenity: our own picker, with the first filter's extensions.
        LOG_INFO("no system file dialog ({}); using the built-in picker", answer.error);
        std::vector<std::string> exts;
        if (filters && count > 0)
        {
            std::string pattern = filters[0].pattern;
            for (size_t at = 0; at <= pattern.size();)
            {
                size_t end = pattern.find(';', at);
                if (end == std::string::npos) end = pattern.size();
                if (end > at) exts.push_back(pattern.substr(at, end - at));
                at = end + 1;
            }
        }
        bool noWindow = false;
        if (FilePicker_Run(out, title, exts, folder, noWindow)) return true;
        if (noWindow)
            Platform_MessageBox(AppInfo::kTitle, "No file dialog could be opened on this desktop.\n\n" + fallback,
                                MsgButtons::Ok, MsgIcon::Error);
        return false;
    }
    if (answer.ok) out = answer.path;
    return answer.ok;
}
}  // namespace

bool Dialog_PickDiscImage(std::filesystem::path& out)
{
    // (Xbox game folders only in a build with those cores; the small consoles' endings only of those the hub shows, as
    // install.cpp kInstallImageFilter)
    static const std::string pattern = [] {
        std::string p = "iso;rvz;wia;wbfs;ciso;gcz;nfs;xiso;xex;xbe;dol";
        for (const std::string& e : Install_Endings()) p += ";" + e;
        return p;
    }();
    static const SDL_DialogFileFilter filters[] =
    {
        { AppInfo::kHasXbox360 || AppInfo::kHasXbox ? "Game images or unpacked Xbox games" : "Image files of GameCube/Wii discs",
          pattern.c_str() },
        { "All files", "*" },
    };
    return PickFile(out, filters, 2, "Select your disc image",
                    "Put the disc image into " + (Platform_UserDir() / "game").string() + ", or write iso = <path to it> into " +
                        (Platform_UserDir() / "config.ini").string() + ", then start the program again.");
}

bool Dialog_PickZip(std::filesystem::path& out, const std::string& title)
{
    static const SDL_DialogFileFilter filters[] = { { "Zip files", "zip" }, { "All files", "*" } };
    return PickFile(out, filters, 2, title.c_str(),
                    "The README's Project+ section has the command that does the same.");
}

bool Dialog_PickKeyFile(std::filesystem::path& out, const std::string& title)
{
    static const SDL_DialogFileFilter filters[] = { { "Key files", "key;bin;txt;rif;rap;dkey" }, { "All files", "*" } };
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
    return PickFile(out, infinity ? inf : sky, 2, title.c_str(),
                    infinity ? "Copy the figure file into the infinity folder instead."
                             : "Copy the figure file into the skylanders folder instead.");
}

// The progress window's size. Its text is SDL's debug font, 8 dots a letter, drawn at 1.5 times the size: that many letters fit between the
// margins, and the longest first line there is (install_ui.cpp) has 48.
static constexpr int kProgressW = 640, kProgressH = 170, kProgressMargin = 21;
static constexpr float kProgressTextScale = 1.5f;
static constexpr int kProgressLetters = (int)((kProgressW - 2 * kProgressMargin) / (SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE * kProgressTextScale));

// What ProgressDialog::impl points at.
struct ProgressState
{
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    std::string line1, line2;
    bool cancel = false;
    SDL_FRect button{};   // the Cancel button
};

ProgressDialog::ProgressDialog(const std::string& caption, const std::string& upperLine, const std::string& lowerLine)
{
    ProgressState* st = new ProgressState;
    impl = st;
    st->line1 = upperLine;
    st->line2 = Text_End(lowerLine, kProgressLetters);   // (a path)
    if (!SDL_CreateWindowAndRenderer(caption.c_str(), kProgressW, kProgressH, 0, &st->window, &st->renderer))
        LOG_WARN("the progress window could not be created: {}", SDL_GetError());
    st->button = SDL_FRect{(float)(kProgressW - 110), (float)(kProgressH - 46), 90.0f, 30.0f};
}

ProgressDialog::~ProgressDialog()
{
    ProgressState* st = (ProgressState*)impl;
    if (st->renderer) SDL_DestroyRenderer(st->renderer);
    if (st->window) SDL_DestroyWindow(st->window);
    delete st;
}

bool ProgressDialog::Update(uint64_t completed, uint64_t overall)
{
    ProgressState& dialogState = *(ProgressState*)impl;
    const SDL_WindowID dialogWindowId = dialogState.window ? SDL_GetWindowID(dialogState.window) : 0;

    // Take every waiting event off the queue.
    SDL_Event pendingEvent;
    while (SDL_PollEvent(&pendingEvent))
    {
        // (closed while this window is up: whoever shows it asks UiWindow_CloseAsked, and the next UiWindow_Pump says it)
        s_closeAsked = s_closeAsked || ClosesLauncher(pendingEvent);

        // With the launcher open, window events of any other window are dropped untouched.
        if (s_startupWindow && pendingEvent.type >= SDL_EVENT_WINDOW_FIRST && pendingEvent.type <= SDL_EVENT_WINDOW_LAST)
        {
            const SDL_WindowID eventWindowId = pendingEvent.window.windowID;
            if (eventWindowId != SDL_GetWindowID(s_startupWindow) && eventWindowId != dialogWindowId) continue;
        }

        Input_HandleEvent(pendingEvent);
        if (!dialogState.window) continue;

        if (pendingEvent.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
        {
            const SDL_FPoint clickPoint{pendingEvent.button.x, pendingEvent.button.y};
            if (pendingEvent.button.windowID == dialogWindowId && SDL_PointInRectFloat(&clickPoint, &dialogState.button))
                dialogState.cancel = true;
        }
        else if (pendingEvent.type == SDL_EVENT_KEY_DOWN)
        {
            if (pendingEvent.key.windowID == dialogWindowId && pendingEvent.key.key == SDLK_ESCAPE) dialogState.cancel = true;
        }
        else if (pendingEvent.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
        {
            if (pendingEvent.window.windowID == dialogWindowId) dialogState.cancel = true;
        }
    }

    SDL_Renderer* drawTarget = dialogState.renderer;
    if (drawTarget)
    {
        // Text is drawn at 1.5 times the size, so its positions are given divided by that.
        constexpr float kLineScale = kProgressTextScale;
        constexpr float kLineLeft = kProgressMargin / kLineScale;
        constexpr float kFirstLineTop = 21.0f / kLineScale;
        constexpr float kSecondLineTop = 45.0f / kLineScale;

        SDL_SetRenderDrawColor(drawTarget, 18, 18, 20, 255);
        SDL_RenderClear(drawTarget);

        const SDL_FRect trackRect{20.0f, 76.0f, (float)(kProgressW - 40), 22.0f};
        SDL_SetRenderDrawColor(drawTarget, 60, 60, 64, 255);
        SDL_RenderFillRect(drawTarget, &trackRect);

        float doneWidth = 0.0f;
        if (overall != 0)
            doneWidth = (float)((double)trackRect.w * (double)std::min(completed, overall) / (double)overall);
        const SDL_FRect doneRect{trackRect.x, trackRect.y, doneWidth, trackRect.h};
        SDL_SetRenderDrawColor(drawTarget, 50, 120, 220, 255);
        SDL_RenderFillRect(drawTarget, &doneRect);

        SDL_SetRenderScale(drawTarget, kLineScale, kLineScale);
        SDL_SetRenderDrawColor(drawTarget, 220, 220, 220, 255);
        SDL_RenderDebugText(drawTarget, kLineLeft, kFirstLineTop, dialogState.line1.c_str());
        SDL_SetRenderDrawColor(drawTarget, 150, 150, 150, 255);
        SDL_RenderDebugText(drawTarget, kLineLeft, kSecondLineTop, dialogState.line2.c_str());
        SDL_SetRenderScale(drawTarget, 1.0f, 1.0f);

        SDL_SetRenderDrawColor(drawTarget, 90, 90, 96, 255);
        SDL_RenderFillRect(drawTarget, &dialogState.button);
        SDL_SetRenderDrawColor(drawTarget, 235, 235, 235, 255);
        SDL_RenderDebugText(drawTarget, dialogState.button.x + 21.0f, dialogState.button.y + 11.0f,
                            dialogState.cancel ? "...." : "Cancel");

        SDL_RenderPresent(drawTarget);
    }
    return dialogState.cancel;
}
