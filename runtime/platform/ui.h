// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// What the launcher, the in-game notices and the installer need from the platform: the
// ImGui platform backend (Win32 or SDL3; rendering is ImGui's D3D11 backend everywhere),
// the launcher's window, and the installer's file and progress dialogs.
#include <cstdint>
#include <filesystem>
#include <string>

// ---------------------------------------------------------------- ImGui platform backend
// For the current ImGui context and a window (HWND / SDL_Window*).
void UiBackend_Init(void* window);
void UiBackend_NewFrame();
void UiBackend_Shutdown();

// ---------------------------------------------------------------- launcher window
// Creates the launcher window (hidden until UiWindow_Show), centered on the desktop.
void* UiWindow_Create(const char* title, int width, int height);
void UiWindow_Show();
// Handles pending window events. False once the user closed the window; resizeW/H are the
// new client size when it changed (else 0).
bool UiWindow_Pump(uint32_t& resizeW, uint32_t& resizeH);
// Takes the window's pending messages while the hub's thread waits for something (an install),
// so the system doesn't call the window "Not responding" (and the hang watchdog doesn't report
// a freeze, platform/win32/crash.cpp). What they say (a resize, closing) is kept for the next
// UiWindow_Pump.
void UiWindow_KeepResponding();
void UiWindow_Destroy();
// The launcher's window borderless fullscreen on its monitor, or back as it was
void UiWindow_SetFullscreen(bool on);
bool UiWindow_Fullscreen();
// The launcher's window above all others (a game inside it has Keep window on top), or not
void UiWindow_SetOnTop(bool on);

// ---------------------------------------------------------------- the desktop
// Opens a web page in the default browser, or a folder in the file manager.
void Shell_OpenUrl(const std::string& url);
void Shell_OpenFolder(const std::filesystem::path& dir);

// ---------------------------------------------------------------- installer dialogs
// Asks for the disc image to install from (false: canceled).
bool Dialog_PickDiscImage(std::filesystem::path& out);
// Asks for a .zip file (a mod's download, e.g. Project+'s), with this title (false: canceled).
bool Dialog_PickZip(std::filesystem::path& out, const std::string& title);
// Asks for a key file (the Wii common key, install/wii_key.h), with this title (false: canceled).
bool Dialog_PickKeyFile(std::filesystem::path& out, const std::string& title);
// Asks for a folder (the hub's game folders: ui/library.h), with this title (false: canceled).
bool Dialog_PickFolder(std::filesystem::path& out, const std::string& title);
// Asks for a GameCube save or memory card file to import (save_import.h), with this title
bool Dialog_PickSaveFile(std::filesystem::path& out, const std::string& title);
// Asks for a GBA ROM or BIOS file (the integrated GBA: hw/gba_core.h), with this title
bool Dialog_PickGbaFile(std::filesystem::path& out, const std::string& title, bool bios);
// Asks for a Skylanders figure file (.sky / .bin / .dmp) or a Disney Infinity one (.bin), with
// this title, starting in this folder (ios/usb/figures.h)
bool Dialog_PickFigureFile(std::filesystem::path& out, const std::string& title, bool infinity);

// Progress of a long operation, with a way to cancel it.
class ProgressDialog
{
public:
    ProgressDialog(const std::string& title, const std::string& line1, const std::string& line2);
    ~ProgressDialog();
    // Shows the progress; true if the user asked to cancel.
    bool Update(uint64_t done, uint64_t total);

private:
    void* impl;
};
