// SPDX-License-Identifier: GPL-3.0-or-later
// Windows side of the user interface: the launcher window and the installer's dialogs. They
// are drawn with ImGui on its Win32 backend inside a plain Win32 window; picking a file and
// showing install progress use the shell's own COM dialogs (IFileOpenDialog, IProgressDialog).
#include "app_info.h"
#include "../../cpu/game_dll.h"
#include "../../install/install.h"
#include "../../install/releases.h"
#include "../../log.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>
#include <shellapi.h>   // ShellExecuteW
#include <shlobj.h>     // IProgressDialog
#include <shobjidl.h>   // IFileOpenDialog

#include <imgui.h>
#include <imgui_impl_win32.h>

#include "../ui.h"
#include "test_window.h"

// ImGui's Win32 message handler; its header leaves the declaration to the user (it would pull
// in windows.h for everyone otherwise)
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// input.cpp: hands the first non-XInput (SDL) pad to ImGui, once per ImGui frame
void Pad_PushMenuNavigation();

// UTF-8 text as UTF-16 for the Windows calls
static std::wstring Widen(const std::string& s)
{
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);   // (length first)
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

// ---------------------------------------------------------------- ImGui platform backend
void UiBackend_Init(void* window) { ImGui_ImplWin32_Init(window); }

void UiBackend_NewFrame()
{
    ImGui_ImplWin32_NewFrame();
    Pad_PushMenuNavigation();   // (after the backend: it only reads XInput pad 0)
}

void UiBackend_Shutdown() { ImGui_ImplWin32_Shutdown(); }

// ---------------------------------------------------------------- the start-up (launcher) window
namespace
{
HWND s_startupWindow = nullptr;                // the launcher's window (null when there is none)
HRESULT s_comInit = E_FAIL;               // what CoInitializeEx said in UiWindow_Create
bool s_quit = false;   // the user closed the launcher window
uint32_t s_pendingWidth = 0, s_pendingHeight = 0;    // new client size not yet handed to UiWindow_Pump
std::vector<std::filesystem::path> s_dropped;   // UiWindow_TakeDropped
const std::wstring s_launcherClass = std::wstring(AppInfo::kNameW) + L"Launcher";   // window class name

// The launcher window's messages. ImGui sees each one first; resizing and closing are only
// noted here and acted on by the hub's loop (UiWindow_Pump).
LRESULT CALLBACK HandleStartupWindowMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    LRESULT done = 0;
    if (TestWindow_Message(hwnd, msg, wp, lp, done, [](DWORD idle) {
            LOG_WARN("test window: Windows activated the hub's window ({} ms after the last key or mouse input), the focus goes back", idle);
        }))
        return done;
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return TRUE;   // (ImGui used it)
    switch (msg)
    {
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED)   // (a minimised window keeps its last real size)
        {
            s_pendingWidth = LOWORD(lp);
            s_pendingHeight = HIWORD(lp);
            return 0;
        }
        break;
    case WM_GETMINMAXINFO:
        // (Windows allows no window larger than the desktop; a test one may be, UiWindow_Create)
        if (TestWindow_On()) reinterpret_cast<MINMAXINFO*>(lp)->ptMaxTrackSize = { 8192, 8192 };
        break;
    case WM_DROPFILES:
    {
        const HDROP drop = reinterpret_cast<HDROP>(wp);
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        s_dropped.clear();   // (the newest drop counts)
        for (UINT i = 0; i < count; i++)
        {
            std::wstring name(DragQueryFileW(drop, i, nullptr, 0) + 1, L'\0');   // (+ 1: it writes a zero behind it)
            name.resize(DragQueryFileW(drop, i, name.data(), (UINT)name.size()));
            if (!name.empty()) s_dropped.emplace_back(name);
        }
        DragFinish(drop);
        return 0;
    }
    case WM_CLOSE:
        s_quit = true;   // (the window stays; UiWindow_Destroy removes it)
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
}

void* UiWindow_Create(const char* title, int width, int height)
{
    // COM for the file dialogs, on this (the hub's) thread
    s_comInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = HandleStartupWindowMessage;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));   // (32512: the standard arrow)
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));               // the program's icon (resource 1)
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));   // (else the stock application icon)
    wc.lpszClassName = s_launcherClass.c_str();
    RegisterClassW(&wc);
    // no bigger than 90 % of the desktop's work area (without the taskbar), centred in it
    RECT work{};
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0))
    {
        width = std::min(width, (int)((work.right - work.left) * 9 / 10));
        height = std::min(height, (int)((work.bottom - work.top) * 9 / 10));
    }
    // (test aid: RECOMP_UI_SIZE=<w>x<h> with RECOMP_TEST_WINDOW: exactly that inside, on any monitor)
    if (int w = 0, h = 0; TestWindow_On() && getenv("RECOMP_UI_SIZE") && sscanf(getenv("RECOMP_UI_SIZE"), "%dx%d", &w, &h) == 2)
    {
        RECT r{ 0, 0, w, h };
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        width = r.right - r.left;
        height = r.bottom - r.top;
    }
    int x = work.left + std::max(0, (int)(work.right - work.left) - width) / 2;
    int y = work.top + std::max(0, (int)(work.bottom - work.top) - height) / 2;
    if (TestWindow_On()) TestWindow_Place(width, height, x, y);   // (a test run: the second monitor)
    // (WS_CLIPCHILDREN: a game may draw in a child window of this one)
    s_startupWindow = CreateWindowExW(TestWindow_ExStyle(), s_launcherClass.c_str(), Widen(title).c_str(),
                               WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, width, height, nullptr, nullptr, inst, nullptr);
    DragAcceptFiles(s_startupWindow, TRUE);   // (a game, or its folder: UiWindow_TakeDropped)
    s_quit = false;
    s_pendingWidth = s_pendingHeight = 0;
    return s_startupWindow;
}

void UiWindow_Show()
{
    if (TestWindow_On()) TestWindow_Show(s_startupWindow);   // (a test run never takes the focus)
    else ShowWindow(s_startupWindow, SW_SHOWDEFAULT);
    UpdateWindow(s_startupWindow);
}

// GetTickCount64 of the hub thread's last look at its messages: the "Not responding" watch
// (crash.cpp) logs how long ago that was, to tell a thread stuck somewhere from one that keeps
// looking but that Windows still calls hung
std::atomic<uint64_t> g_uiPumpMs{ 0 };

bool UiWindow_Pump(uint32_t& resizeW, uint32_t& resizeH)
{
    g_uiPumpMs = GetTickCount64();   // (the hang watch sees that the hub still looks)
    // handle everything that is waiting
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
    {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    // hand out a size change once
    resizeW = s_pendingWidth;
    resizeH = s_pendingHeight;
    s_pendingWidth = s_pendingHeight = 0;
    return !s_quit;
}

std::vector<std::filesystem::path> UiWindow_TakeDropped() { return std::exchange(s_dropped, {}); }

void UiWindow_KeepResponding()
{
    g_uiPumpMs = GetTickCount64();
    // take the waiting messages; a resize or close stays noted for the next UiWindow_Pump
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
    {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

namespace
{
bool s_launcherFullscreen = false;
WINDOWPLACEMENT s_savedPlacement{ sizeof(WINDOWPLACEMENT) };
}

void UiWindow_SetFullscreen(bool on)
{
    if (!s_startupWindow || on == s_launcherFullscreen) return;
    s_launcherFullscreen = on;
    if (on)
    {
        GetWindowPlacement(s_startupWindow, &s_savedPlacement);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(MonitorFromWindow(s_startupWindow, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongW(s_startupWindow, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN);
        const RECT& m = mi.rcMonitor;   // (the whole monitor, taskbar included)
        SetWindowPos(s_startupWindow, HWND_TOP, m.left, m.top, m.right - m.left, m.bottom - m.top,
                     SWP_FRAMECHANGED | TestWindow_PosFlags());
    }
    else
    {
        // framed again, where and how big it was before
        SetWindowLongW(s_startupWindow, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN);
        SetWindowPlacement(s_startupWindow, &s_savedPlacement);
        SetWindowPos(s_startupWindow, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED | TestWindow_PosFlags());
    }
}

bool UiWindow_Fullscreen() { return s_launcherFullscreen; }

void UiWindow_SetOnTop(bool on)
{
    // (its dialogs, windows it owns, stay above it, so they come along into the top band)
    if (s_startupWindow)
        SetWindowPos(s_startupWindow, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void* UiWindow_Handle() { return s_startupWindow; }

void UiWindow_Destroy()
{
    if (s_startupWindow) DestroyWindow(s_startupWindow);
    UnregisterClassW(s_launcherClass.c_str(), GetModuleHandleW(nullptr));
    s_startupWindow = nullptr;
    // undo UiWindow_Create's CoInitializeEx, if it worked
    if (SUCCEEDED(s_comInit)) CoUninitialize();
    s_comInit = E_FAIL;
}

// ---------------------------------------------------------------- the desktop
// (the shell's "open" verb: the default browser for a web address, Explorer for a folder)
void Shell_OpenUrl(const std::string& url)
{
    ShellExecuteW(nullptr, L"open", Widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void Shell_OpenFolder(const std::filesystem::path& dir)
{
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---------------------------------------------------------------- open-file and folder pickers (game setup)
namespace
{
// COM set up for as long as this object lives (the dialogs also run with no launcher window,
// which is what normally sets COM up); undone only if this call did it
struct ComInitGuard
{
    HRESULT result;
    ComInitGuard() : result(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~ComInitGuard()
    {
        if (SUCCEEDED(result)) CoUninitialize();
    }
    ComInitGuard(const ComInitGuard&) = delete;
    ComInitGuard& operator=(const ComInitGuard&) = delete;
};
}   // namespace

namespace
{
// The shell's open dialog: a file (with these filters, the first one selected) or, with
// `folder`, a folder. True when the user picked one (its path is in `out`).
bool PickFile(std::filesystem::path& out, const COMDLG_FILTERSPEC* filters, UINT count, const std::wstring& title,
              bool folder = false)
{
    ComInitGuard com;   // (declared first, so it outlives the dialog below)
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return false;
    if (folder)
    {
        FILEOPENDIALOGOPTIONS options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_PICKFOLDERS);
    }
    else
    {
        dialog->SetFileTypes(count, filters);
        dialog->SetFileTypeIndex(1);   // (1-based: the first filter)
    }
    dialog->SetTitle(title.c_str());
    bool picked = false;
    IShellItem* item = nullptr;
    // Show fails when the user cancels
    if (SUCCEEDED(dialog->Show(nullptr)) && SUCCEEDED(dialog->GetResult(&item)))
    {
        PWSTR chosen = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen)))
        {
            out = chosen;
            CoTaskMemFree(chosen);
            picked = true;
        }
        item->Release();
    }
    dialog->Release();
    return picked;
}
}   // namespace

bool Dialog_PickDiscImage(std::filesystem::path& out)
{
    // (Xbox game folders only in a build with those cores)
    COMDLG_FILTERSPEC filters[] = { { AppInfo::kHasXbox360 || AppInfo::kHasXbox ? L"Game images and Xbox game folders"
                                                                                  : L"GameCube and Wii disc images",
                                      kInstallImageFilter },
                                    { L"All files", L"*.*" } };
    return PickFile(out, filters, 2, L"Select your disc image");
}

bool Dialog_PickZip(std::filesystem::path& out, const std::string& title)
{
    COMDLG_FILTERSPEC filters[] = { { L"Zip files", L"*.zip" }, { L"All files", L"*.*" } };
    return PickFile(out, filters, 2, Widen(title));
}

bool Dialog_PickKeyFile(std::filesystem::path& out, const std::string& title)
{
    COMDLG_FILTERSPEC filters[] = { { L"Key files", L"*.key;*.bin;*.txt;*.rif;*.rap;*.dkey" }, { L"All files", L"*.*" } };
    return PickFile(out, filters, 2, Widen(title));
}

bool Dialog_PickFolder(std::filesystem::path& out, const std::string& title)
{
    return PickFile(out, nullptr, 0, Widen(title), true);
}

bool Dialog_PickSaveFile(std::filesystem::path& out, const std::string& title)
{
    COMDLG_FILTERSPEC filters[] = { { L"GameCube saves and memory cards", L"*.gci;*.gcs;*.sav;*.raw;*.gcp;*.mci" },
                                    { L"All files", L"*.*" } };
    return PickFile(out, filters, 2, Widen(title));
}

bool Dialog_PickGbaFile(std::filesystem::path& out, const std::string& title, bool bios)
{
    COMDLG_FILTERSPEC roms[] = { { L"Game Boy Advance ROMs", L"*.gba;*.gbc;*.gb;*.agb;*.cgb;*.sgb;*.mb" }, { L"All files", L"*.*" } };
    COMDLG_FILTERSPEC biosFiles[] = { { L"GBA BIOS", L"*.bin;*.rom" }, { L"All files", L"*.*" } };
    return PickFile(out, bios ? biosFiles : roms, 2, Widen(title));
}

bool Dialog_PickFigureFile(std::filesystem::path& out, const std::string& title, bool infinity)
{
    COMDLG_FILTERSPEC sky[] = { { L"Skylander files", L"*.sky;*.bin;*.dmp;*.dump" }, { L"All files", L"*.*" } };
    COMDLG_FILTERSPEC inf[] = { { L"Infinity figure files", L"*.bin" }, { L"All files", L"*.*" } };
    return PickFile(out, infinity ? inf : sky, 2, Widen(title));
}

// ---------------------------------------------------------------- progress dialog
// What ProgressDialog::impl points to: COM for the dialog's lifetime, and the dialog (null when
// it could not be made; Update then just reports "not cancelled")
struct ProgressDialogImpl
{
    ComInitGuard com;
    IProgressDialog* dialog = nullptr;
};

ProgressDialog::ProgressDialog(const std::string& title, const std::string& line1, const std::string& line2)
{
    auto* d = new ProgressDialogImpl;
    impl = d;
    if (FAILED(CoCreateInstance(CLSID_ProgressDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d->dialog))))
    {
        d->dialog = nullptr;
        return;
    }
    d->dialog->SetTitle(Widen(title).c_str());
    d->dialog->SetLine(1, Widen(line1).c_str(), FALSE, nullptr);
    d->dialog->SetLine(2, Widen(line2).c_str(), TRUE, nullptr);   // (TRUE: a long path is shortened with "...")
    // (AUTOTIME: the dialog works out the time left by itself)
    d->dialog->StartProgressDialog(nullptr, nullptr, PROGDLG_NORMAL | PROGDLG_AUTOTIME, nullptr);
}

ProgressDialog::~ProgressDialog()
{
    auto* d = static_cast<ProgressDialogImpl*>(impl);
    if (d->dialog)
    {
        d->dialog->StopProgressDialog();
        d->dialog->Release();
    }
    delete d;
}

bool ProgressDialog::Update(uint64_t done, uint64_t total)
{
    auto* d = static_cast<ProgressDialogImpl*>(impl);
    if (!d->dialog) return false;
    d->dialog->SetProgress64(done, total);
    return d->dialog->HasUserCancelled() != FALSE;
}
