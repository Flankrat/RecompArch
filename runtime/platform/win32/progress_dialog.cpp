// SPDX-License-Identifier: GPL-3.0-or-later
// The progress window (platform/ui.h ProgressDialog) on Windows. A player gets the shell's own (IProgressDialog). That one opens on the main
// monitor and takes the keyboard, and gives nobody a say in it; so a test run (test_window.h) gets a small window of ours instead, on the
// second monitor and without the focus, with the same lines and a Cancel button.
#include "../ui.h"
#include "../../log.h"
#include "test_window.h"

#include <windows.h>
#include <shlobj.h>   // IProgressDialog

#include <algorithm>
#include <string>
#include <utility>

namespace
{
// UTF-8 text as UTF-16 for the Windows calls
std::wstring Widen(const std::string& s)
{
    std::wstring w((size_t)MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0), L'\0');   // (length first)
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), (int)w.size());
    return w;
}

// What ProgressDialog::impl points to: the shell's window (null when it could not be made; Update then just reports "not cancelled"), with COM
// for its lifetime, or the test run's
struct Impl
{
    HRESULT com = E_FAIL;
    IProgressDialog* dialog = nullptr;
    HWND window = nullptr;
    std::wstring line1, line2;
    int percent = 0;
    bool cancelled = false;
};

constexpr int kWide = 420, kHigh = 130;   // (the test run's: its inside)

LRESULT CALLBACK TestProgressMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    LRESULT done = 0;
    if (TestWindow_Message(hwnd, msg, wp, lp, done, [](DWORD idle) {
            LOG_WARN("test window: Windows activated the progress window ({} ms after the last key or mouse input), the focus goes back", idle);
        }))
        return done;
    Impl* d = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (d && (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)))
    {
        d->cancelled = true;
        return 0;
    }
    if (d && msg == WM_PAINT)
    {
        PAINTSTRUCT p;
        HDC dc = BeginPaint(hwnd, &p);
        SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
        SetBkMode(dc, TRANSPARENT);
        RECT first{ 12, 12, kWide - 12, 32 }, second{ 12, 34, kWide - 12, 54 }, bar{ 12, 62, 12 + (kWide - 24) * d->percent / 100, 78 };
        DrawTextW(dc, d->line1.c_str(), -1, &first, DT_SINGLELINE | DT_NOPREFIX);
        DrawTextW(dc, d->line2.c_str(), -1, &second, DT_SINGLELINE | DT_NOPREFIX | DT_PATH_ELLIPSIS);
        FillRect(dc, &bar, GetSysColorBrush(COLOR_HIGHLIGHT));
        EndPaint(hwnd, &p);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND OpenTestProgress(Impl* d, const std::wstring& title)
{
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = TestProgressMessage;
    wc.hInstance = inst;
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.lpszClassName = L"RecompArchTestProgress";
    RegisterClassW(&wc);   // (again: it is there already)
    RECT r{ 0, 0, kWide, kHigh };
    AdjustWindowRect(&r, WS_CAPTION | WS_SYSMENU, FALSE);
    int x = 0, y = 0;
    TestWindow_Place(r.right - r.left, r.bottom - r.top, x, y);
    HWND w = CreateWindowExW(TestWindow_ExStyle(), wc.lpszClassName, title.c_str(), WS_CAPTION | WS_SYSMENU, x, y, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    if (!w) return nullptr;
    SetWindowLongPtrW(w, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(d));
    CreateWindowExW(0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE, kWide - 92, kHigh - 38, 80, 26, w, reinterpret_cast<HMENU>((INT_PTR)IDCANCEL), inst, nullptr);
    TestWindow_Show(w);
    return w;
}
}   // namespace

ProgressDialog::ProgressDialog(const std::string& title, const std::string& line1, const std::string& line2)
{
    auto* d = new Impl;
    impl = d;
    if (TestWindow_On())
    {
        d->line1 = Widen(line1), d->line2 = Widen(line2);
        d->window = OpenTestProgress(d, Widen(title));
        return;
    }
    d->com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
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
    auto* d = static_cast<Impl*>(impl);
    if (d->window) DestroyWindow(d->window);
    if (d->dialog)
    {
        d->dialog->StopProgressDialog();
        d->dialog->Release();
    }
    if (SUCCEEDED(d->com)) CoUninitialize();
    delete d;
}

bool ProgressDialog::Update(uint64_t done, uint64_t total)
{
    auto* d = static_cast<Impl*>(impl);
    if (d->window)
    {
        const int percent = total ? (int)(std::min(done, total) * 100 / total) : 0;
        if (percent != std::exchange(d->percent, percent)) InvalidateRect(d->window, nullptr, TRUE);
        return d->cancelled;
    }
    if (!d->dialog) return false;
    d->dialog->SetProgress64(done, total);
    return d->dialog->HasUserCancelled() != FALSE;
}
